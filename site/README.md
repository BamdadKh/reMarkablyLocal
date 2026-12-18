# Web site

The site your [server](../server/README.md) serves: your library in the browser (with new folders, importing, moving, renaming and the trash) and pairing of devices. Plain
HTML, CSS and JavaScript with no build step; the server sends these files as they are.

| File | What |
|---|---|
| `index.html`, `site.js`, `site.css` | The page. It talks to the server's `/site/api/*` |
| `setup.js` | Optional: copies reMarkable's fonts and page templates from your own desktop app (after `node desktop-app/tools/setup.js`) into `vendor/` |
| `vendor/` | Git-ignored. Never commit anything in it |

The layout follows reMarkable's account pages and web app, written from scratch: no file of theirs is used or
included. The server reads these files when it starts, so restart it after changing them.
