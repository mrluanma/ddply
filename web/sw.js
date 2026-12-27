// Cache-first service worker: makes the game load offline and installable.
// @CACHE_VERSION@ is replaced at build time with a hash of the wasm so each
// deploy uses a fresh cache (see cmake/stamp_sw.cmake).
const CACHE = 'ddply-@CACHE_VERSION@';
const ASSETS = [
  './',
  'index.html',
  'index.js',
  'index.wasm',
  'manifest.webmanifest',
  'icon-192.png',
  'icon-512.png',
];

self.addEventListener('install', (e) => {
  e.waitUntil(caches.open(CACHE).then((c) => c.addAll(ASSETS)).then(() => self.skipWaiting()));
});

self.addEventListener('activate', (e) => {
  e.waitUntil(
    caches.keys().then((keys) =>
      Promise.all(keys.filter((k) => k !== CACHE).map((k) => caches.delete(k)))
    ).then(() => self.clients.claim())
  );
});

self.addEventListener('fetch', (e) => {
  if (e.request.method !== 'GET') return;
  // Network-first: fresh deploys take effect immediately; the cache is the
  // offline fallback. (Cache-first here would pin players to whichever version
  // they first downloaded until a full reload cycle.)
  e.respondWith(
    fetch(e.request).then((resp) => {
      if (resp && resp.status === 200 && resp.type === 'basic') {
        const copy = resp.clone();
        caches.open(CACHE).then((c) => c.put(e.request, copy));
      }
      return resp;
    }).catch(() => caches.match(e.request).then((hit) => hit || caches.match('index.html')))
  );
});
