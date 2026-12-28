// Adaptive layout + asset-free procedural drawing for 庄园消消乐: a soft
// rounded tile pad per cell with a hand-drawn manor icon (chick, apple,
// berry, clover, grape, carrot), special-effect overlays, ice layers, and a
// UTF-8 TrueType text pipeline for the Chinese UI. The scene is composed by
// main.cpp from these primitives so this file stays free of interaction state.
#pragma once

#include <SDL3/SDL.h>

#include <string>
#include <vector>

#include "game.hpp"

struct Layout {
    bool portrait = false;

    SDL_FRect boardRect{};  // outer rounded panel behind the 8x8 grid
    float cellSize = 0;     // square tile size (pad included)
    float cellGap = 0;      // gap between cells

    // HUD (side panel in landscape, header band in portrait)
    SDL_FRect hudPanel{};
    SDL_FRect levelRect{};     // "第N关 · 名字" band
    SDL_FRect goalRects[3]{};  // one per goal (icon + progress text)
    int goalCount = 0;
    SDL_FRect movesRect{};
    SDL_FRect scoreRect{};
    SDL_FRect starBarRect{};  // star meter track
    SDL_FRect feedRect{};     // lifetime 饲料 counter

    SDL_FRect restartBtn{};
    SDL_FRect prevLvlBtn{};
    SDL_FRect nextLvlBtn{};
    SDL_FRect hintBtn{};
    SDL_FRect shuffleBtn{};
    SDL_FRect muteBtn{};
    SDL_FRect helpBtn{};

    // Tutorial overlay: a centred modal, laid out independently of the board.
    SDL_FRect tutPanel{};
    SDL_FRect tutTitle{};
    SDL_FRect tutDiagram{};
    SDL_FRect tutText{};
    SDL_FRect tutDots{};
    SDL_FRect tutBack{};
    SDL_FRect tutNext{};
    SDL_FRect tutClose{};
    float tutTextPx = 15.0f;

    // Win/lose modal buttons (centred modal drawn over the board).
    SDL_FRect modalPanel{};
    SDL_FRect modalBtnA{};
    SDL_FRect modalBtnSingle{};  // primary (下一关 / 重试本关)
    SDL_FRect modalBtnB{};  // secondary (重玩本关)
    float modalTextPx = 18.0f;

    SDL_FRect versionAnchor{};  // bottom-right point for the faint version text
    float uiTextPx = 16.0f;
};

Layout computeLayout(float w, float h, int goalCount);

// Cell rect inside boardRect.
inline SDL_FRect cellRect(const Layout& L, int r, int c) {
    return SDL_FRect{L.boardRect.x + c * (L.cellSize + L.cellGap),
                     L.boardRect.y + r * (L.cellSize + L.cellGap), L.cellSize, L.cellSize};
}

inline SDL_FColor rgba(int r, int g, int b, int a = 255) {
    return SDL_FColor{r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

class GlyphFont;  // antialiased UTF-8 TrueType font, defined in render.cpp

class Renderer {
public:
    bool init(SDL_Renderer* r);
    void shutdown();  // free the font atlas before the SDL renderer is destroyed

    void clear(SDL_FColor c);
    void fillRect(SDL_FRect rc, SDL_FColor c);
    void fillRoundedRect(SDL_FRect rc, float radius, SDL_FColor c);
    void drawCircle(float cx, float cy, float radius, SDL_FColor c);
    void fillConvex(const SDL_FPoint* pts, int n, SDL_FColor c);

    // One board cell: pad + creature/obstacle + selection highlight.
    // selected: 0 none, 1 selected, 2 hint glow. pulse is free-running seconds.
    void drawCell(SDL_FRect rc, const Cell& cell, int selected, float alpha, float pulse, int iconOffset, float pieceScale = 1.0f, double pieceAngle = 0.0);
    void drawHintBrackets(SDL_FRect rc, float alpha, float pulse);  // 提示红角标（可画在空格上）
    void drawObstacleOverlay(SDL_FRect rc, CellType type, float alpha = 1.0f);
    void drawRocketPiece(SDL_FRect rc, float scale = 1.0f, float alpha = 1.0f);
    void drawObstacleSprite(int slot, SDL_FRect rc, float alpha = 1.0f);
    void drawBackground(SDL_FRect screen);
    void drawTilePad(SDL_FRect rc, float alpha = 1.0f);
    void drawIce(SDL_FRect rc, int layers);
    void drawStar(float cx, float cy, float radius, bool filled);
    void drawSpeaker(SDL_FRect rc, bool muted, SDL_FColor c);
    void drawBulb(SDL_FRect rc, SDL_FColor c);  // hint light-bulb icon

    // UTF-8 text. `px` is the cap/line pixel height; (x, y) is the top-left.
    void drawText(float x, float y, float px, SDL_FColor c, const char* str);
    float textWidth(float px, const char* str) const;
    float textHeight(float px) const;

    // CJK-aware wrap: breaks on spaces OR between any two non-ASCII characters.
    std::vector<std::string> wrapText(float px, float maxW, const char* str) const;

    SDL_Renderer* sdl() const { return r_; }

    // Draws one creature sprite centered in box (kind 0..6).
    void drawPieceSprite(int kind, SDL_FRect box, float scale, float alpha, double angle = 0.0);

private:
    GlyphFont* font_ = nullptr;
    SDL_Renderer* r_ = nullptr;
    SDL_Texture* pieceTex_[40] = {};
    SDL_Texture* bgTex_ = nullptr;
    SDL_Texture* obsTex_[8] = {};
};
