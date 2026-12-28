#include "render.hpp"

#include "assets_embed.h"
#include "stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "font_chars.h"    // kFontCodepoints / kFontCodepointCount
#include "font_data.h"     // embedded Chinese TrueType subset
#include "stb_truetype.h"  // declarations; implementation lives in stb_impl.cpp

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
// SDL3's web backend doesn't surface iOS Safari's env(safe-area-inset-*); read
// the values the shell exposes as CSS variables on :root, converted from CSS
// (logical) pixels to the device pixels the layout works in.
EM_JS(double, sai_inset, (const char* prop), {
    // CSS px（= layout 的pt单位）。不得乘 devicePixelRatio——computeLayout
    // 的 w/h 输入是点数（像素/scale），insets 乘 dpr 会 3 倍虚增压缩棋盘
    return parseFloat(getComputedStyle(document.documentElement).getPropertyValue(UTF8ToString(prop))) || 0;
});
#endif

namespace {
constexpr float kPi = 3.14159265358979323846f;

// Decode one UTF-8 character to a codepoint; returns bytes consumed (>=1).
int utf8Next(const char*& p, uint32_t& cp) {
    const unsigned char* s = (const unsigned char*)p;
    if (s[0] < 0x80) {
        cp = s[0];
        p += 1;
        return 1;
    }
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        p += 2;
        return 2;
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        p += 3;
        return 3;
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
        (s[3] & 0xC0) == 0x80) {
        cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) |
             (s[3] & 0x3F);
        p += 4;
        return 4;
    }
    cp = 0xFFFD;
    p += 1;
    return 1;
}
}  // namespace

// Antialiased TrueType text: the embedded Chinese font subset is baked once
// into a glyph atlas texture; strings draw as textured quads tinted to the
// requested color and scaled (with linear filtering) so they stay smooth at
// any size.
class GlyphFont {
public:
    bool init(SDL_Renderer* r) {
        r_ = r;
        atlasW_ = 2048;
        atlasH_ = 2048;
        std::vector<unsigned char> alpha((size_t)atlasW_ * atlasH_, 0);
        int n = (int)kFontCodepointCount;
        packed_.resize(n);
        stbtt_pack_context pc;
        if (!stbtt_PackBegin(&pc, alpha.data(), atlasW_, atlasH_, 0, 1, nullptr)) return false;
        stbtt_PackSetOversampling(&pc, 2, 2);
        stbtt_pack_range range{};
        range.font_size = bakePx_;
        range.first_unicode_codepoint_in_range = 0;
        range.array_of_unicode_codepoints = (int*)kFontCodepoints;
        range.num_chars = n;
        range.chardata_for_range = packed_.data();
        if (!stbtt_PackFontRanges(&pc, kFontTTF, 0, &range, 1)) {
            stbtt_PackEnd(&pc);
            SDL_Log("font: glyph atlas overflow (%d codepoints)", n);
            return false;
        }
        stbtt_PackEnd(&pc);
        for (int i = 0; i < n; ++i) index_[(uint32_t)kFontCodepoints[i]] = i;

        stbtt_fontinfo info;
        stbtt_InitFont(&info, kFontTTF, stbtt_GetFontOffsetForIndex(kFontTTF, 0));
        float sc = stbtt_ScaleForPixelHeight(&info, bakePx_);
        // CJK 参考字形：取子集中墨迹最满（字盒最高）的表意字。「国」不一定在
        // 子集里（只收字面量后没有文案用它）；也不能取码点表第一个 CJK——
        // 那是「一」，一根横线字盒又窄又高悬，当参考会把修正方向算反
        uint32_t refCp = 0;
        int refY0 = 0, refY1 = 0, refH = 0;
        for (int i = 0; i < n; ++i) {
            uint32_t cp = (uint32_t)kFontCodepoints[i];
            if (cp < 0x4E00 || cp > 0x9FFF) continue;
            int tx0 = 0, ty0 = 0, tx1 = 0, ty1 = 0;
            if (stbtt_GetCodepointBox(&info, cp, &tx0, &ty0, &tx1, &ty1) && ty1 - ty0 > refH) {
                refH = ty1 - ty0;
                refCp = cp;
                refY0 = ty0;
                refY1 = ty1;
            }
        }
        // Cap height: prefer the CJK reference box; fall back to 'H', then ascent.
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (refCp) {
            capBaked_ = refY1 * sc;
        } else if (stbtt_GetCodepointBox(&info, 'H', &x0, &y0, &x1, &y1) && y1 > 0) {
            capBaked_ = y1 * sc;
        } else {
            int asc = 0, desc = 0, gap = 0;
            stbtt_GetFontVMetrics(&info, &asc, &desc, &gap);
            capBaked_ = 0.80f * asc * sc;
        }

        // 数字语境字符（0-9 / % + -）逐字形对齐 CJK 视觉中心：同基线下数字
        // 底部不下探（汉字下探），视觉中心偏高；3/3、+30g、50% 随汉字居中。
        // 句读标点（. , ! ? 等）保持基线对齐——居中会让它们浮起来。
        if (refCp) {
            int ay0 = refY0;
            float cjkC = (refY0 + refY1) * 0.5f;
            auto center = [&](int cp) {
                    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
                    if (stbtt_GetCodepointBox(&info, cp, &bx0, &by0, &bx1, &by1) && by1 != by0)
                        dropBaked_[cp] = ((by0 + by1) * 0.5f - cjkC) * sc;
                };
            for (int cp = '0'; cp <= '9'; ++cp) center(cp);
            for (int cp : {'/', '%', '+', '-'}) center(cp);
            // 全角低标点。，、：该字体字盒悬在行间中部，违反中文排版
            // （应贴行底）。把墨迹底缘（yMin）拉到参考汉字墨迹底缘处。
            for (int cp : {0x3001, 0x3002, 0xFF0C}) {
                int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
                if (stbtt_GetCodepointBox(&info, cp, &bx0, &by0, &bx1, &by1) && by1 != by0)
                    dropBaked_[cp] = (by0 - ay0) * sc;
            }
        }

        std::vector<unsigned char> rgbaBuf((size_t)atlasW_ * atlasH_ * 4);
        for (size_t i = 0; i < (size_t)atlasW_ * atlasH_; ++i) {
            rgbaBuf[i * 4 + 0] = 255;
            rgbaBuf[i * 4 + 1] = 255;
            rgbaBuf[i * 4 + 2] = 255;
            rgbaBuf[i * 4 + 3] = alpha[i];
        }
        atlas_ =
            SDL_CreateTexture(r_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, atlasW_, atlasH_);
        if (!atlas_) return false;
        SDL_UpdateTexture(atlas_, nullptr, rgbaBuf.data(), atlasW_ * 4);
        SDL_SetTextureBlendMode(atlas_, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(atlas_, SDL_SCALEMODE_LINEAR);
        return true;
    }

    void destroy() {
        if (atlas_) SDL_DestroyTexture(atlas_);
        atlas_ = nullptr;
    }

    float width(float px, const char* s) const {
        float w = 0;
        const char* p = s;
        while (*p) {
            uint32_t cp;
            utf8Next(p, cp);
            auto it = index_.find(cp);
            if (it != index_.end()) w += packed_[it->second].xadvance;
            else w += bakePx_ * 0.5f;  // missing glyph: keep the line flowing
        }
        return w * (px / bakePx_);
    }

    float height(float px) const { return capBaked_ * (px / bakePx_); }

    void draw(float x, float y, float px, SDL_FColor col, const char* s) {
        if (!atlas_) return;
        float scale = px / bakePx_;
        SDL_SetTextureColorModFloat(atlas_, col.r, col.g, col.b);
        SDL_SetTextureAlphaModFloat(atlas_, col.a);
        float cx = 0, cy = capBaked_;  // baseline so the cap top lands at y
        const char* p = s;
        while (*p) {
            uint32_t cp;
            utf8Next(p, cp);
            auto it = index_.find(cp);
            if (it == index_.end()) {
                cx += bakePx_ * 0.5f;
                continue;
            }
            stbtt_aligned_quad q;
            stbtt_GetPackedQuad(packed_.data(), atlasW_, atlasH_, it->second, &cx, &cy, &q, 0);
            SDL_FRect src{q.s0 * atlasW_, q.t0 * atlasH_, (q.s1 - q.s0) * atlasW_,
                          (q.t1 - q.t0) * atlasH_};
            float drop = (cp < 0x10000) ? dropBaked_[cp] : 0.0f;
            SDL_FRect dst{x + q.x0 * scale, y + (q.y0 + drop) * scale, (q.x1 - q.x0) * scale,
                          (q.y1 - q.y0) * scale};
            SDL_RenderTexture(r_, atlas_, &src, &dst);
        }
    }

private:
    SDL_Renderer* r_ = nullptr;
    SDL_Texture* atlas_ = nullptr;
    float bakePx_ = 40.0f;
    float capBaked_ = 0;
    float dropBaked_[0x10000] = {};
    int atlasW_ = 0, atlasH_ = 0;
    std::vector<stbtt_packedchar> packed_;
    std::unordered_map<uint32_t, int> index_;
};

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

static void layoutButtons(Layout& L, float x, float y, float w, float h, float gap) {
    // Six buttons share a row: restart, prev level, next level, hint, mute, ?.
    float bw = (w - 5 * gap) / 6.0f;
    SDL_FRect* bs[6] = {&L.restartBtn, &L.prevLvlBtn, &L.nextLvlBtn,
                        &L.hintBtn,    &L.muteBtn,     &L.helpBtn};
    for (int i = 0; i < 6; ++i) *bs[i] = SDL_FRect{x + i * (bw + gap), y, bw, h};
}

static void layoutModal(Layout& L, float w, float h) {
    float pw = std::min(w * 0.80f, h * 0.94f);
    float ph = std::min(h * 0.68f, pw * 1.25f);
    L.modalPanel = SDL_FRect{(w - pw) * 0.5f, (h - ph) * 0.5f, pw, ph};
    L.modalTextPx = std::clamp(pw * 0.058f, 12.0f, 30.0f);
    float bh = std::max(34.0f, ph * 0.13f);
    float bw = std::min(pw * 0.42f, bh * 4.6f);
    float gap = pw * 0.06f;
    float by = L.modalPanel.y + ph - ph * 0.09f - bh;
    // A/B 为双按钮居中排列；modalBtnSingle 为单按钮居中（玩法说明用）
    L.modalBtnA = SDL_FRect{L.modalPanel.x + (pw - 2 * bw - gap) * 0.5f, by, bw, bh};
    L.modalBtnB = SDL_FRect{L.modalBtnA.x + bw + gap, by, bw, bh};
    L.modalBtnSingle = SDL_FRect{L.modalPanel.x + (pw - bw) * 0.5f, by, bw, bh};
}

static void layoutTutorial(Layout& L, float w, float h) {
    const bool tutWide = w >= h * 1.6f;
    float pw, ph;
    if (tutWide) {
        pw = std::min(w * 0.80f, h * 2.2f);
        ph = std::min(h * 0.88f, pw * 0.62f);
    } else {
        pw = std::min(w * 0.92f, h * 0.72f);
        ph = std::min(h * 0.80f, pw * 1.45f);
    }
    L.tutPanel = SDL_FRect{(w - pw) * 0.5f, (h - ph) * 0.5f, pw, ph};

    const float tpad = std::min(pw, ph) * 0.07f;
    L.tutTextPx = std::clamp(std::min(pw * 0.045f, ph * 0.062f), 11.0f, 26.0f);
    const float innerX = L.tutPanel.x + tpad;
    const float innerR = L.tutPanel.x + pw - tpad;
    const float innerY = L.tutPanel.y + tpad;
    const float innerW = innerR - innerX;

    const float ctrlH = std::max(26.0f, ph * 0.13f);
    const float ctrlW = std::min(std::max(ctrlH * 2.4f, pw * 0.20f), (innerW - tpad) * 0.5f);
    const float ctrlY = L.tutPanel.y + ph - tpad - ctrlH;
    L.tutBack = SDL_FRect{innerX, ctrlY, ctrlW, ctrlH};
    L.tutNext = SDL_FRect{innerR - ctrlW, ctrlY, ctrlW, ctrlH};

    const float dotsH = L.tutTextPx * 1.6f;
    L.tutDots = SDL_FRect{innerX, ctrlY - tpad * 0.4f - dotsH, innerW, dotsH};

    const float closeS = std::clamp(ctrlH * 0.9f, 22.0f, 40.0f);
    L.tutClose = SDL_FRect{innerR - closeS, innerY, closeS, closeS};

    const float titleH = L.tutTextPx * 1.5f;
    L.tutTitle = SDL_FRect{innerX, innerY, innerW - closeS - tpad * 0.5f, titleH};

    const float bodyTop = innerY + titleH + tpad * 0.5f;
    const float bodyBot = L.tutDots.y - tpad * 0.4f;
    if (tutWide) {
        const float dw = innerW * 0.42f;
        L.tutDiagram = SDL_FRect{innerX, bodyTop, dw, bodyBot - bodyTop};
        L.tutText = SDL_FRect{innerX + dw + tpad, bodyTop, innerW - dw - tpad,
                              bodyBot - bodyTop};
    } else {
        const float dh = (bodyBot - bodyTop) * 0.44f;
        L.tutDiagram = SDL_FRect{innerX, bodyTop, innerW, dh};
        L.tutText = SDL_FRect{innerX, bodyTop + dh + tpad * 0.5f, innerW,
                              (bodyBot - bodyTop) - dh - tpad * 0.5f};
    }
}

static Layout layoutCore(float w, float h, int goalCount) {
    Layout L;
    L.portrait = h > w;
    L.goalCount = std::clamp(goalCount, 0, 3);
    const float margin = std::max(8.0f, std::min(w, h) * 0.022f);
    const float gap = std::max(4.0f, std::min(w, h) * 0.010f);

    if (!L.portrait) {
        // Landscape: HUD panel on the left, square board on the right.
        float hudW = std::clamp(w * 0.27f, 190.0f, w * 0.36f);
        L.hudPanel = SDL_FRect{margin, margin, hudW, h - 2 * margin};

        float availW = w - 3 * margin - hudW;
        float availH = h - 2 * margin;
        // 8 列 x 14 行的竖长棋盘：以高度为主导
        float pitch = std::min(availW / (float)kCols, availH / (float)kRows);
        L.cellGap = pitch * 0.03f;
        L.cellSize = pitch - L.cellGap;
        float boardW = pitch * kCols, boardH = pitch * kRows;
        L.boardRect = SDL_FRect{2 * margin + hudW + (availW - boardW) * 0.5f,
                                margin + (availH - boardH) * 0.5f, boardW, boardH};

        L.uiTextPx = std::clamp(L.cellSize * 0.30f, 12.0f, 30.0f);

        // HUD column: level name, moves, score, star bar, goals, feed, buttons.
        float px = L.hudPanel.x + margin;
        float pw = hudW - 2 * margin;
        float y = L.hudPanel.y + margin;
        L.levelRect = SDL_FRect{px, y, pw, L.uiTextPx * 1.5f};
        y += L.levelRect.h + gap * 1.2f;
        L.movesRect = SDL_FRect{px, y, pw, L.uiTextPx * 2.4f};
        y += L.movesRect.h + gap;
        L.scoreRect = SDL_FRect{px, y, pw, L.uiTextPx * 1.3f};
        y += L.scoreRect.h + gap;
        L.starBarRect = SDL_FRect{px, y, pw, L.uiTextPx * 1.1f};
        y += L.starBarRect.h + gap * 1.4f;
        float goalH = std::max(L.uiTextPx * 1.9f, L.cellSize * 0.62f);
        for (int i = 0; i < L.goalCount; ++i) {
            L.goalRects[i] = SDL_FRect{px, y, pw, goalH};
            y += goalH + gap * 0.6f;
        }
        L.feedRect = SDL_FRect{px, y, pw, L.uiTextPx * 1.3f};

        float btnH = std::clamp(pw * 0.16f, 26.0f, 54.0f);
        layoutButtons(L, px, L.hudPanel.y + L.hudPanel.h - margin - btnH, pw, btnH, gap * 0.7f);
    } else {
        // Portrait: compact HUD header, board centered below, buttons under it.
        L.hudPanel = SDL_FRect{margin, margin, w - 2 * margin, 0};

        float headPx = std::clamp(std::min(w * 0.048f, h * 0.024f), 13.0f, 30.0f);
        L.uiTextPx = headPx;
        float y = margin;
        // 第一行：关卡（左）| 鱼食（中）| 重排（右）——单行紧凑
        float third = (w - 2 * margin) / 3.0f;
        L.levelRect = SDL_FRect{margin, y, third, headPx * 1.4f};
        L.feedRect = SDL_FRect{margin + third, y, third, headPx * 1.4f};
        L.scoreRect = SDL_FRect{margin + 2 * third, y, third, headPx * 1.4f};
        y += L.levelRect.h + gap * 0.7f;
        // 第二行：进度条（全宽，视频版比例较粗）
        L.movesRect = SDL_FRect{margin, y, w - 2 * margin, headPx * 1.5f};
        y += L.movesRect.h + gap * 0.7f;
        L.starBarRect = SDL_FRect{margin, y, 0, 0};
        float goalH = headPx * 2.2f;
        float gw = (w - 2 * margin - (L.goalCount - 1) * gap) / std::max(1, L.goalCount);
        if (L.goalCount > 0) {
            for (int i = 0; i < L.goalCount; ++i)
                L.goalRects[i] = SDL_FRect{margin + i * (gw + gap), y, gw, goalH};
            y += goalH + gap;
        }

        // Board fills the remaining width-bound space; buttons sit below it.
        float btnH = std::clamp(std::min(w * 0.10f, h * 0.052f), 28.0f, 56.0f);
        float availH = h - y - margin - btnH - gap;
        float availW = w - 2 * std::min(margin, 6.0f);  // 棋盘近乎边缘到边缘（视频风格）
        float pitch = std::min(availW / (float)kCols, availH / (float)kRows);
        L.cellGap = pitch * 0.03f;
        L.cellSize = pitch - L.cellGap;
        float boardW = pitch * kCols, boardH = pitch * kRows;
        L.boardRect = SDL_FRect{(w - boardW) * 0.5f,
                                y + std::max(0.0f, (availH - boardH) * 0.5f), boardW, boardH};
        // 视频版底栏：提示/打乱两个大椭圆居中，重玩/换关/音/? 小圆钮贴边
        {
            float smallS = btnH * 0.72f;
            float bigW = std::min(w * 0.30f, 150.0f);
            float bigH = btnH * 1.05f;
            float midY = h - margin - bigH;
            float centerX = w / 2.0f;
            float bigGap = gap * 1.5f;
            L.hintBtn = SDL_FRect{centerX - bigW - bigGap / 2, midY, bigW, bigH};
            L.shuffleBtn = SDL_FRect{centerX + bigGap / 2, midY, bigW, bigH};
            float sy = h - margin - smallS;
            L.restartBtn = SDL_FRect{margin, sy, smallS, smallS};
            L.prevLvlBtn = SDL_FRect{margin + smallS + gap * 0.5f, sy, smallS, smallS};
            L.nextLvlBtn = SDL_FRect{margin + 2 * (smallS + gap * 0.5f), sy, smallS, smallS};
            L.muteBtn = SDL_FRect{w - margin - smallS, sy, smallS, smallS};
            L.helpBtn = SDL_FRect{w - margin - 2 * smallS - gap * 0.5f, sy, smallS, smallS};
        }
        L.hudPanel.h = y - margin;  // header band only
    }

    layoutModal(L, w, h);
    layoutTutorial(L, w, h);
    L.versionAnchor = SDL_FRect{w - margin, h - margin, 0, 0};
    return L;
}

static void offsetLayout(Layout& L, float dx, float dy) {
    auto sh = [&](SDL_FRect& r) { r.x += dx; r.y += dy; };
    sh(L.boardRect);
    sh(L.hudPanel);
    sh(L.levelRect);
    for (auto& g : L.goalRects) sh(g);
    sh(L.movesRect);
    sh(L.scoreRect);
    sh(L.starBarRect);
    sh(L.feedRect);
    sh(L.restartBtn);
    sh(L.prevLvlBtn);
    sh(L.nextLvlBtn);
    sh(L.hintBtn);
    sh(L.shuffleBtn);
    sh(L.muteBtn);
    sh(L.helpBtn);
    sh(L.tutPanel);
    sh(L.tutTitle);
    sh(L.tutDiagram);
    sh(L.tutText);
    sh(L.tutDots);
    sh(L.tutBack);
    sh(L.tutNext);
    sh(L.tutClose);
    sh(L.modalPanel);
    sh(L.modalBtnA);
    sh(L.modalBtnB);
    sh(L.modalBtnSingle);
    sh(L.versionAnchor);
}

Layout computeLayout(float w, float h, int goalCount) {
    // Inset the playfield by the platform safe area (iOS status bar / home
    // indicator when launched as a standalone PWA). The background still fills
    // the whole canvas; only the content is inset. Zero everywhere else.
    float insT = 0, insB = 0, insL = 0, insR = 0;
#ifdef __EMSCRIPTEN__
    insT = (float)sai_inset("--sai-top");
    insB = (float)sai_inset("--sai-bottom");
    insL = (float)sai_inset("--sai-left");
    insR = (float)sai_inset("--sai-right");
#endif
    float cw = w - insL - insR, ch = h - insT - insB;
    if (cw > ch * 1.05f) {
        // 横屏/桌面：竖版视口居中（pillarbox），高度铺满，两侧透出农场背景
        float vw = std::min(cw, ch * 0.60f);
        Layout L = layoutCore(vw, ch, goalCount);
        offsetLayout(L, (cw - vw) * 0.5f + insL, insT);
        return L;
    }
    Layout L = layoutCore(cw, ch, goalCount);
    if (insL != 0 || insT != 0) offsetLayout(L, insL, insT);
    return L;
}

// ---------------------------------------------------------------------------
// Renderer plumbing
// ---------------------------------------------------------------------------
bool Renderer::init(SDL_Renderer* r) {
    r_ = r;
    // SDL3 默认 draw blend mode 是 NONE——不设置则所有矢量图形的 alpha
    // 失效（连线渐隐、遮罩、粒子、AA 边缘全部渲染成不透明）
    SDL_SetRenderDrawBlendMode(r_, SDL_BLENDMODE_BLEND);
    font_ = new GlyphFont();
    if (!font_->init(r_)) {
        SDL_Log("font init failed, continuing without text");
        delete font_;
        font_ = nullptr;
    }

    // 棋子贴图：原版提取的农场/生活图标（40 种）+ 障碍物贴图
    static const struct { const unsigned char* data; unsigned int len; } kPngs[40] = {
        {kPiece1, kPiece1_len}, {kPiece2, kPiece2_len}, {kPiece3, kPiece3_len}, {kPiece4, kPiece4_len},
        {kPiece5, kPiece5_len}, {kPiece6, kPiece6_len}, {kPiece7, kPiece7_len}, {kPiece8, kPiece8_len},
        {kPiece9, kPiece9_len}, {kPiece10, kPiece10_len}, {kPiece11, kPiece11_len}, {kPiece12, kPiece12_len},
        {kPiece13, kPiece13_len}, {kPiece14, kPiece14_len}, {kPiece15, kPiece15_len}, {kPiece16, kPiece16_len},
        {kPiece17, kPiece17_len}, {kPiece18, kPiece18_len}, {kPiece19, kPiece19_len}, {kPiece20, kPiece20_len},
        {kPiece21, kPiece21_len}, {kPiece22, kPiece22_len}, {kPiece23, kPiece23_len}, {kPiece24, kPiece24_len},
        {kPiece25, kPiece25_len}, {kPiece26, kPiece26_len}, {kPiece27, kPiece27_len}, {kPiece28, kPiece28_len},
        {kPiece29, kPiece29_len}, {kPiece30, kPiece30_len}, {kPiece31, kPiece31_len}, {kPiece32, kPiece32_len},
        {kPiece33, kPiece33_len}, {kPiece34, kPiece34_len}, {kPiece35, kPiece35_len}, {kPiece36, kPiece36_len},
        {kPiece37, kPiece37_len}, {kPiece38, kPiece38_len}, {kPiece39, kPiece39_len}, {kPiece40, kPiece40_len},
    };
    for (int i = 0; i < 40; ++i) {
        int w = 0, h = 0, ch = 0;
        unsigned char* px = stbi_load_from_memory(kPngs[i].data, (int)kPngs[i].len, &w, &h, &ch, 4);
        if (!px) continue;
        SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
        if (surf) {
            pieceTex_[i] = SDL_CreateTextureFromSurface(r_, surf);
            if (pieceTex_[i]) SDL_SetTextureScaleMode(pieceTex_[i], SDL_SCALEMODE_LINEAR);
            SDL_DestroySurface(surf);
        }
        stbi_image_free(px);
    }
    // 障碍贴图
    static const struct { const unsigned char* data; unsigned int len; int slot; } kObs[] = {
        {kObs_Stone, kObs_Stone_len, 0},
        {kObs_Ice1, kObs_Ice1_len, 1},
        {kObs_Ice2, kObs_Ice2_len, 2},
        {kObs_Ice3, kObs_Ice3_len, 3},
        {kObs_Wood, kObs_Wood_len, 4},
        {kObs_Magnet, kObs_Magnet_len, 5},
        {kObs_Vine, kObs_Vine_len, 6},
        {kObs_Flip, kObs_Flip_len, 7},
    };
    // 农场场景背景
    {
        int w = 0, h = 0, ch = 0;
        unsigned char* px = stbi_load_from_memory(kBgFarm, (int)kBgFarm_len, &w, &h, &ch, 4);
        if (px) {
            SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
            if (surf) {
                bgTex_ = SDL_CreateTextureFromSurface(r_, surf);
                if (bgTex_) SDL_SetTextureScaleMode(bgTex_, SDL_SCALEMODE_LINEAR);
                SDL_DestroySurface(surf);
            }
            stbi_image_free(px);
        }
    }
    for (auto& o : kObs) {
        int w = 0, h = 0, ch = 0;
        unsigned char* px = stbi_load_from_memory(o.data, (int)o.len, &w, &h, &ch, 4);
        if (!px) continue;
        SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
        if (surf) {
            obsTex_[o.slot] = SDL_CreateTextureFromSurface(r_, surf);
            if (obsTex_[o.slot]) SDL_SetTextureScaleMode(obsTex_[o.slot], SDL_SCALEMODE_LINEAR);
            SDL_DestroySurface(surf);
        }
        stbi_image_free(px);
    }
    return true;
}

void Renderer::shutdown() {
    if (bgTex_) {
        SDL_DestroyTexture(bgTex_);
        bgTex_ = nullptr;
    }
    for (auto*& t : pieceTex_) {
        if (t) { SDL_DestroyTexture(t); t = nullptr; }
    }
    for (auto*& t : obsTex_) {
        if (t) { SDL_DestroyTexture(t); t = nullptr; }
    }
    if (font_) {
        font_->destroy();
        delete font_;
        font_ = nullptr;
    }
}

void Renderer::clear(SDL_FColor c) {
    SDL_SetRenderDrawColorFloat(r_, c.r, c.g, c.b, c.a);
    SDL_RenderClear(r_);
}

void Renderer::fillRect(SDL_FRect rc, SDL_FColor c) {
    SDL_SetRenderDrawColorFloat(r_, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(r_, &rc);
}

void Renderer::fillConvex(const SDL_FPoint* pts, int n, SDL_FColor c) {
    if (n < 3) return;
    SDL_FPoint center{0, 0};
    for (int i = 0; i < n; ++i) {
        center.x += pts[i].x;
        center.y += pts[i].y;
    }
    center.x /= n;
    center.y /= n;

    // Antialiasing: a ~1px fringe of vertices offset radially outward at alpha 0,
    // so the GPU interpolates a smooth edge. Where this fringe overlaps another
    // shape of the same opaque color it resolves to that color (no seams).
    constexpr float kAA = 1.2f;
    SDL_FColor edge = c;
    edge.a = 0.0f;

    std::vector<SDL_Vertex> v;
    v.reserve(2 * n + 1);
    v.push_back(SDL_Vertex{center, c, {0, 0}});          // 0: center
    for (int i = 0; i < n; ++i)                          // 1..n: inner perimeter (solid)
        v.push_back(SDL_Vertex{pts[i], c, {0, 0}});
    for (int i = 0; i < n; ++i) {                        // n+1..2n: outer fringe (transparent)
        float dx = pts[i].x - center.x, dy = pts[i].y - center.y;
        float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) len = 1.0f;
        SDL_FPoint o{pts[i].x + dx / len * kAA, pts[i].y + dy / len * kAA};
        v.push_back(SDL_Vertex{o, edge, {0, 0}});
    }

    std::vector<int> idx;
    idx.reserve(n * 9);
    const int inner = 1, outer = 1 + n;
    for (int i = 0; i < n; ++i) {
        int a = inner + i, b = inner + (i + 1) % n;
        int oa = outer + i, ob = outer + (i + 1) % n;
        idx.push_back(0);  idx.push_back(a);  idx.push_back(b);   // interior fan
        idx.push_back(a);  idx.push_back(b);  idx.push_back(ob);  // fringe quad
        idx.push_back(a);  idx.push_back(ob); idx.push_back(oa);
    }
    SDL_RenderGeometry(r_, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

void Renderer::drawCircle(float cx, float cy, float radius, SDL_FColor c) {
    constexpr int kN = 20;
    SDL_FPoint pts[kN];
    for (int i = 0; i < kN; ++i) {
        float a = 2 * kPi * i / kN;
        pts[i] = SDL_FPoint{cx + radius * std::cos(a), cy + radius * std::sin(a)};
    }
    fillConvex(pts, kN, c);
}

void Renderer::fillRoundedRect(SDL_FRect rc, float radius, SDL_FColor c) {
    radius = std::min(radius, std::min(rc.w, rc.h) * 0.5f);
    constexpr int kSeg = 5;
    std::vector<SDL_FPoint> pts;
    pts.reserve((kSeg + 1) * 4);

    struct Corner {
        float cx, cy, a0;
    };
    const Corner corners[4] = {
        {rc.x + radius, rc.y + radius, 180.0f},               // top-left
        {rc.x + rc.w - radius, rc.y + radius, 270.0f},        // top-right
        {rc.x + rc.w - radius, rc.y + rc.h - radius, 0.0f},   // bottom-right
        {rc.x + radius, rc.y + rc.h - radius, 90.0f},         // bottom-left
    };
    for (const auto& cn : corners) {
        for (int s = 0; s <= kSeg; ++s) {
            float a = (cn.a0 + 90.0f * s / kSeg) * kPi / 180.0f;
            pts.push_back(SDL_FPoint{cn.cx + radius * std::cos(a), cn.cy + radius * std::sin(a)});
        }
    }
    fillConvex(pts.data(), (int)pts.size(), c);
}

void Renderer::drawPieceSprite(int kind, SDL_FRect box, float scale, float alpha, double angle) {
    if (kind < 0 || kind > 39) return;
    SDL_Texture* t = pieceTex_[kind];
    if (!t) return;
    float w = box.w * scale, h = box.h * scale;
    SDL_FRect dst{box.x + (box.w - w) * 0.5f, box.y + (box.h - h) * 0.5f, w, h};
    SDL_SetTextureAlphaModFloat(t, alpha);
    if (angle != 0.0)
        SDL_RenderTextureRotated(r_, t, nullptr, &dst, angle, nullptr, SDL_FLIP_NONE);
    else
        SDL_RenderTexture(r_, t, nullptr, &dst);
}

// 障碍贴图绘制。slot: 0 stone 1-3 ice1-3 4 wood 5 magnet 6 vine
void Renderer::drawObstacleSprite(int slot, SDL_FRect rc, float alpha) {
    if (slot < 0 || slot > 6) return;
    SDL_Texture* t = obsTex_[slot];
    if (!t) return;
    SDL_SetTextureAlphaModFloat(t, alpha);
    SDL_RenderTexture(r_, t, nullptr, &rc);
}

void Renderer::drawTilePad(SDL_FRect rc, float alpha) {
    // 视频原版结构：深绿斜面底边 + 平坦浅绿米色面，无高光无投影
    fillRoundedRect(rc, rc.w * 0.18f, rgba(40, 104, 42, (int)(255 * alpha)));
    SDL_FRect face{rc.x + rc.w * 0.02f, rc.y + rc.h * 0.02f, rc.w * 0.96f, rc.h * 0.88f};
    fillRoundedRect(face, rc.w * 0.15f, rgba(223, 237, 189, (int)(255 * alpha)));
}

// 障碍物的程序化覆盖视觉：石头/木头/磁铁/藤蔓/翻转/火箭
void Renderer::drawObstacleOverlay(SDL_FRect rc, CellType type, float alpha) {
    switch (type) {
        case CellType::Stone: {
            // 灰石块
            fillRoundedRect(rc, rc.w * 0.18f, rgba(122, 126, 134, (int)(235 * alpha)));
            SDL_FRect hi{rc.x + rc.w * 0.12f, rc.y + rc.h * 0.10f, rc.w * 0.5f, rc.h * 0.22f};
            fillRoundedRect(hi, hi.h * 0.5f, rgba(170, 174, 182, (int)(160 * alpha)));
            break;
        }
        case CellType::Wood: {
            // 木箱
            fillRoundedRect(rc, rc.w * 0.12f, rgba(150, 104, 56, (int)(235 * alpha)));
            float m = rc.w * 0.1f;
            SDL_FRect inner{rc.x + m, rc.y + m, rc.w - 2 * m, rc.h - 2 * m};
            fillRoundedRect(inner, rc.w * 0.08f, rgba(176, 128, 74, (int)(220 * alpha)));
            // 对角钉线
            SDL_FPoint p[4] = {{inner.x, inner.y}, {inner.x + inner.w * 0.12f, inner.y},
                               {inner.x + inner.w, inner.y + inner.h}, {inner.x + inner.w * 0.88f, inner.y + inner.h}};
            fillConvex(p, 4, rgba(150, 104, 56, (int)(200 * alpha)));
            break;
        }
        case CellType::Magnet: {
            // 深蓝底 + 马蹄磁铁
            fillRoundedRect(rc, rc.w * 0.18f, rgba(70, 90, 130, (int)(200 * alpha)));
            float cx = rc.x + rc.w * 0.5f, cy = rc.y + rc.h * 0.46f;
            // 磁铁弧（用圆环近似）
            drawCircle(cx, cy, rc.w * 0.30f, rgba(220, 60, 60, (int)(255 * alpha)));
            drawCircle(cx, cy, rc.w * 0.16f, rgba(70, 90, 130, (int)(255 * alpha)));
            fillRect(SDL_FRect{rc.x + rc.w * 0.2f, cy, rc.w * 0.6f, rc.h * 0.5f}, rgba(70, 90, 130, (int)(255 * alpha)));
            // 两极
            fillRect(SDL_FRect{cx - rc.w * 0.30f, cy + rc.w * 0.08f, rc.w * 0.14f, rc.w * 0.20f}, rgba(240, 240, 245, (int)(255 * alpha)));
            fillRect(SDL_FRect{cx + rc.w * 0.16f, cy + rc.w * 0.08f, rc.w * 0.14f, rc.w * 0.20f}, rgba(240, 240, 245, (int)(255 * alpha)));
            break;
        }
        case CellType::Vine: {
            // 藤蔓：四角绿色缠绕带
            SDL_FColor vine = rgba(60, 150, 70, (int)(220 * alpha));
            float th = rc.w * 0.09f;
            fillRect(SDL_FRect{rc.x, rc.y, rc.w, th}, vine);
            fillRect(SDL_FRect{rc.x, rc.y + rc.h - th, rc.w, th}, vine);
            fillRect(SDL_FRect{rc.x, rc.y, th, rc.h}, vine);
            fillRect(SDL_FRect{rc.x + rc.w - th, rc.y, th, rc.h}, vine);
            // 斜向藤条
            SDL_FPoint p[4] = {{rc.x, rc.y + rc.h * 0.3f}, {rc.x + rc.w * 0.3f, rc.y},
                               {rc.x + rc.w * 0.45f, rc.y}, {rc.x, rc.y + rc.h * 0.48f}};
            fillConvex(p, 4, vine);
            SDL_FPoint q[4] = {{rc.x + rc.w, rc.y + rc.h * 0.52f}, {rc.x + rc.w * 0.55f, rc.y + rc.h},
                               {rc.x + rc.w * 0.7f, rc.y + rc.h}, {rc.x + rc.w, rc.y + rc.h * 0.7f}};
            fillConvex(q, 4, vine);
            break;
        }
        case CellType::Flip: {
            // 翻转格：紫色虚线框 + 中心旋转箭头(用三角示意)
            SDL_FColor fc = rgba(170, 110, 220, (int)(200 * alpha));
            float th = rc.w * 0.07f;
            fillRect(SDL_FRect{rc.x, rc.y, rc.w, th}, fc);
            fillRect(SDL_FRect{rc.x, rc.y + rc.h - th, rc.w, th}, fc);
            fillRect(SDL_FRect{rc.x, rc.y, th, rc.h}, fc);
            fillRect(SDL_FRect{rc.x + rc.w - th, rc.y, th, rc.h}, fc);
            break;
        }
        default:
            break;
    }
}

// 火箭棋子的视觉：红色火箭剪影
void Renderer::drawRocketPiece(SDL_FRect rc, float scale, float alpha) {
    float cx = rc.x + rc.w * 0.5f, cy = rc.y + rc.h * 0.5f;
    float u = rc.w * 0.8f * scale;
    SDL_FColor body = rgba(230, 70, 60, (int)(255 * alpha));
    // 箭体（竖直椭圆近似：用圆+矩形）
    fillRoundedRect(SDL_FRect{cx - u * 0.14f, cy - u * 0.32f, u * 0.28f, u * 0.55f}, u * 0.14f, body);
    // 箭头
    SDL_FPoint nose[3] = {{cx - u * 0.14f, cy - u * 0.30f}, {cx + u * 0.14f, cy - u * 0.30f}, {cx, cy - u * 0.48f}};
    fillConvex(nose, 3, rgba(245, 200, 80, (int)(255 * alpha)));
    // 尾翼
    SDL_FPoint finL[3] = {{cx - u * 0.14f, cy + u * 0.05f}, {cx - u * 0.30f, cy + u * 0.32f}, {cx - u * 0.14f, cy + u * 0.24f}};
    fillConvex(finL, 3, body);
    SDL_FPoint finR[3] = {{cx + u * 0.14f, cy + u * 0.05f}, {cx + u * 0.30f, cy + u * 0.32f}, {cx + u * 0.14f, cy + u * 0.24f}};
    fillConvex(finR, 3, body);
    // 尾焰
    SDL_FPoint flame[3] = {{cx - u * 0.08f, cy + u * 0.24f}, {cx + u * 0.08f, cy + u * 0.24f}, {cx, cy + u * 0.44f}};
    fillConvex(flame, 3, rgba(255, 170, 60, (int)(230 * alpha)));
}

// 一个棋盘格：垫子 + 动物/障碍 + 选中态。
// selected: 0 无, 1 选中, 2 提示高亮
void Renderer::drawCell(SDL_FRect rc, const Cell& cell, int selected, float alpha, float pulse, int iconOffset, float pieceScale, double pieceAngle) {
    // 原版规则：瓷砖垫是棋子的一部分——无子即无垫，消除后透出背景（土壤）
    bool hasContent = (cell.word != 0) ||
                      (cell.type != CellType::Empty && cell.type != CellType::Normal);
    if (!hasContent) return;

    drawTilePad(rc, alpha);

    if (cell.word == kWordRocket || (cell.type == CellType::RocketCell && cell.word > 0)) {
        drawRocketPiece(rc, 1.0f, alpha);
    } else if (cell.word < 0) {
        // 障碍物：真实贴图
        int slot = -1;
        switch (cell.type) {
            case CellType::Stone: slot = 0; break;
            case CellType::Ice1: slot = 1; break;
            case CellType::Ice2: slot = 2; break;
            case CellType::Ice3: slot = 3; break;
            case CellType::Wood: slot = 4; break;
            case CellType::Magnet: slot = 5; break;
            default: break;
        }
        if (slot >= 0) drawObstacleSprite(slot, rc, alpha);
    } else if (cell.word > 0) {
        // 动物/物品棋子：word → 贴图（按关卡偏移轮换图标集）
        SDL_FRect box{rc.x + rc.w * 0.02f, rc.y + rc.h * 0.02f, rc.w * 0.96f, rc.h * 0.92f};
        drawPieceSprite((cell.word - 1 + iconOffset) % 40, box, pieceScale, alpha, pieceAngle);
        // 藤蔓覆盖
        if (cell.type == CellType::Vine) drawObstacleSprite(6, rc, alpha * 0.85f);
        if (cell.type == CellType::Flip) drawObstacleSprite(7, rc, alpha);
    }

    // 选中/提示高亮
    if (selected == 1) {
        float glow = 0.75f + 0.25f * std::sin(pulse * 6.0f);
        fillRoundedRect(rc, rc.w * 0.2f, rgba(80, 220, 90, (int)(70 * glow * alpha)));
        SDL_FColor c = rgba(60, 215, 80, (int)(255 * alpha));
        float m = rc.w * 0.06f, len = rc.w * 0.22f, th = rc.w * 0.06f;
        for (int corner = 0; corner < 4; ++corner) {
            float x = corner % 2 == 0 ? rc.x + m : rc.x + rc.w - m;
            float y = corner < 2 ? rc.y + m : rc.y + rc.h - m;
            float sx = corner % 2 == 0 ? 1 : -1, sy = corner < 2 ? 1 : -1;
            fillRect(SDL_FRect{sx > 0 ? x : x - len, y - th / 2, len, th}, c);
            fillRect(SDL_FRect{x - th / 2, sy > 0 ? y : y - len, th, len}, c);
        }
    } else if (selected == 2) {
        drawHintBrackets(rc, alpha, pulse);
    }
}

// 提示高亮（红角标+脉冲底）——可独立于棋子绘制，用于拖动提示的空目标格
void Renderer::drawHintBrackets(SDL_FRect rc, float alpha, float pulse) {
    float glow = 0.75f + 0.25f * std::sin(pulse * 5.0f);
    fillRoundedRect(rc, rc.w * 0.2f, rgba(255, 80, 50, (int)(100 * glow * alpha)));
    // 红色四角标——与选中态的绿、瓷砖的米色强对比（用户确认更醒目）
    SDL_FColor c = rgba(240, 50, 30, (int)(255 * alpha));
    float m = rc.w * 0.05f, len = rc.w * 0.26f, th = rc.w * 0.075f;
    for (int corner = 0; corner < 4; ++corner) {
        float x = corner % 2 == 0 ? rc.x + m : rc.x + rc.w - m;
        float y = corner < 2 ? rc.y + m : rc.y + rc.h - m;
        float sx = corner % 2 == 0 ? 1 : -1, sy = corner < 2 ? 1 : -1;
        fillRect(SDL_FRect{sx > 0 ? x : x - len, y - th / 2, len, th}, c);
        fillRect(SDL_FRect{x - th / 2, sy > 0 ? y : y - len, th, len}, c);
    }
}

void Renderer::drawIce(SDL_FRect rc, int layers) {
    if (layers <= 0) return;
    int a = layers >= 2 ? 173 : 107;  // ~0.68 / ~0.42 alpha
    fillRoundedRect(rc, rc.w * 0.20f, rgba(150, 205, 245, a));
    // Crystalline diagonal shine lines.
    auto line = [&](float x0, float y0, float x1, float y1, float th) {
        float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) return;
        float nx = -dy / len * th * 0.5f, ny = dx / len * th * 0.5f;
        SDL_FPoint p[4] = {{x0 + nx, y0 + ny}, {x1 + nx, y1 + ny},
                           {x1 - nx, y1 - ny}, {x0 - nx, y0 - ny}};
        fillConvex(p, 4, rgba(255, 255, 255, 190));
    };
    float m = rc.w * 0.16f;
    line(rc.x + m, rc.y + rc.h - m, rc.x + rc.w - m, rc.y + m, rc.w * 0.05f);
    line(rc.x + m * 0.6f, rc.y + rc.h * 0.55f, rc.x + rc.w * 0.45f, rc.y + m * 0.6f,
         rc.w * 0.035f);
    // Frosty border.
    float b = std::max(1.5f, rc.w * 0.03f);
    SDL_FRect in{rc.x + b, rc.y + b, rc.w - 2 * b, rc.h - 2 * b};
    fillRoundedRect(rc, rc.w * 0.20f, rgba(226, 243, 255, 120));
    fillRoundedRect(in, (rc.w - 2 * b) * 0.20f, rgba(150, 205, 245, a));
    if (layers >= 2) {
        // Second layer: a denser inner frost panel.
        SDL_FRect core{rc.x + rc.w * 0.14f, rc.y + rc.h * 0.14f, rc.w * 0.72f, rc.h * 0.72f};
        fillRoundedRect(core, core.w * 0.2f, rgba(210, 235, 252, 90));
    }
}

void Renderer::drawStar(float cx, float cy, float radius, bool filled) {
    std::vector<SDL_FPoint> p(10);
    for (int i = 0; i < 10; ++i) {
        float t = -kPi / 2 + i * kPi / 5;
        float rr = (i % 2 == 0) ? radius : radius * 0.45f;
        p[i] = {cx + std::cos(t) * rr, cy + std::sin(t) * rr};
    }
    fillConvex(p.data(), 10, filled ? rgba(255, 208, 64) : rgba(60, 74, 66));
    if (!filled) return;
    // Crisp top glint.
    drawCircle(cx - radius * 0.18f, cy - radius * 0.22f, radius * 0.14f, rgba(255, 248, 220, 200));
}


void Renderer::drawSpeaker(SDL_FRect rc, bool muted, SDL_FColor c) {
    float cx = rc.x + rc.w * 0.40f, cy = rc.y + rc.h * 0.5f;
    float s = std::min(rc.w, rc.h) * 0.5f;
    float th = std::max(2.2f, s * 0.16f);

    auto thickLine = [&](float x0, float y0, float x1, float y1) {
        float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) return;
        float nx = -dy / len * th * 0.5f, ny = dx / len * th * 0.5f;
        SDL_FPoint p[4] = {{x0 + nx, y0 + ny}, {x1 + nx, y1 + ny},
                           {x1 - nx, y1 - ny}, {x0 - nx, y0 - ny}};
        fillConvex(p, 4, c);
    };

    fillRect(SDL_FRect{cx - s * 0.55f, cy - s * 0.22f, s * 0.30f, s * 0.44f}, c);
    SDL_FPoint cone[3] = {{cx - s * 0.25f, cy - s * 0.20f},
                          {cx - s * 0.25f, cy + s * 0.20f},
                          {cx + s * 0.15f, cy + s * 0.45f}};
    SDL_FPoint cone2[3] = {{cx - s * 0.25f, cy - s * 0.20f},
                           {cx + s * 0.15f, cy - s * 0.45f},
                           {cx + s * 0.15f, cy + s * 0.45f}};
    fillConvex(cone, 3, c);
    fillConvex(cone2, 3, c);

    if (muted) {
        float x0 = cx + s * 0.28f, x1 = cx + s * 0.82f, y0 = cy - s * 0.32f, y1 = cy + s * 0.32f;
        thickLine(x0, y0, x1, y1);
        thickLine(x0, y1, x1, y0);
    } else {
        for (int k = 1; k <= 2; ++k) {
            float rr = s * (0.30f + 0.26f * k);
            float bx = cx + s * 0.18f;
            float prevx = 0, prevy = 0;
            for (int i = 0; i <= 8; ++i) {
                float a = -0.62f + 1.24f * i / 8.0f;
                float px = bx + rr * std::cos(a);
                float py = cy + rr * std::sin(a);
                if (i) thickLine(prevx, prevy, px, py);
                prevx = px;
                prevy = py;
            }
        }
    }
}

void Renderer::drawBulb(SDL_FRect rc, SDL_FColor c) {
    float cx = rc.x + rc.w * 0.5f, cy = rc.y + rc.h * 0.42f;
    float s = std::min(rc.w, rc.h);
    drawCircle(cx, cy, s * 0.26f, c);
    // Base.
    fillRect(SDL_FRect{cx - s * 0.10f, cy + s * 0.24f, s * 0.20f, s * 0.07f}, c);
    fillRect(SDL_FRect{cx - s * 0.10f, cy + s * 0.33f, s * 0.20f, s * 0.06f}, c);
    // Rays.
    for (int i = 0; i < 8; ++i) {
        float t = 2 * kPi * i / 8;
        float x0 = cx + std::cos(t) * s * 0.34f, y0 = cy + std::sin(t) * s * 0.34f;
        float x1 = cx + std::cos(t) * s * 0.44f, y1 = cy + std::sin(t) * s * 0.44f;
        float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-4f) continue;
        float th = s * 0.045f;
        float nx = -dy / len * th * 0.5f, ny = dx / len * th * 0.5f;
        SDL_FPoint p[4] = {{x0 + nx, y0 + ny}, {x1 + nx, y1 + ny},
                           {x1 - nx, y1 - ny}, {x0 - nx, y0 - ny}};
        fillConvex(p, 4, c);
    }
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------

void Renderer::drawText(float x, float y, float px, SDL_FColor c, const char* str) {
    if (font_) font_->draw(x, y, px, c, str);
}

float Renderer::textWidth(float px, const char* str) const {
    return font_ ? font_->width(px, str) : 0.0f;
}

std::vector<std::string> Renderer::wrapText(float px, float maxW, const char* str) const {
    // Split into wrap tokens: ASCII words (no spaces) or single CJK codepoints.
    std::vector<std::string> toks;
    const char* p = str;
    while (*p) {
        const unsigned char* s = (const unsigned char*)p;
        if (*s == ' ') {
            ++p;
            continue;
        }
        if (*s < 0x80) {
            const char* e = p;
            while (*e && *e != ' ' && (unsigned char)*e < 0x80) ++e;
            toks.emplace_back(p, e - p);
            p = e;
        } else {
            uint32_t cp;
            const char* q = p;
            int n = utf8Next(q, cp);
            toks.emplace_back(p, n);
            p = q;
        }
    }
    std::vector<std::string> out;
    std::string line;
    for (auto& t : toks) {
        std::string cand = line.empty() ? t : line + " " + t;
        // CJK chars join without a space.
        if (!line.empty() && (unsigned char)t[0] >= 0x80)
            cand = line + t;
        else if (!line.empty() && (unsigned char)line.back() >= 0x80)
            cand = line + t;
        if (!line.empty() && textWidth(px, cand.c_str()) > maxW) {
            out.push_back(line);
            line = t;
        } else {
            line = cand;
        }
    }
    if (!line.empty()) out.push_back(line);
    return out;
}

float Renderer::textHeight(float px) const { return font_ ? font_->height(px) : px; }

// 背景绘制：cover 模式铺满屏幕
void Renderer::drawBackground(SDL_FRect screen) {
    if (!bgTex_) return;
    float tw = 0, th = 0;
    SDL_GetTextureSize(bgTex_, &tw, &th);
    if (tw < 1 || th < 1) return;
    float scale = std::max(screen.w / tw, screen.h / th);
    float w = tw * scale, h = th * scale;
    SDL_FRect dst{screen.x + (screen.w - w) / 2, screen.y + (screen.h - h) / 2, w, h};
    SDL_RenderTexture(r_, bgTex_, nullptr, &dst);
}
