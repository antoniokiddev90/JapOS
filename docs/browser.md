# JapOS Browser

The JapOS Browser is the `browser` pkg package: a graphical web
browser built on libgui, with its own HTML/CSS engine and JavaScript
by QuickJS. Install and run it with:

```
pkg update
pkg install browser
browser
browser https://example.com/
browser --dump https://example.com/
```

The desktop Browser icon launches `/usr/bin/browser`. The package is
not part of the base system, so the icon reports a launch error until
the package is installed.

## QuickJS port

QuickJS 2026-06-04 from https://bellard.org/quickjs/ is vendored
unmodified in the package source tree under `quickjs/`, under the MIT
license of Fabrice Bellard and Charlie Gordon. The release archive is
`quickjs-2026-06-04.tar.xz` with SHA-256
`b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a`.
Only the embeddable engine is built; the `qjs` interpreter and
`quickjs-libc` are not included. JapOS compatibility headers and glue
live outside the upstream tree. Scripts run with a 32 MiB memory
limit, a 512 KiB stack limit and a 2 second interrupt deadline per
script or callback, so a runaway page cannot freeze the desktop.

## HTML, CSS and DOM subset

Supported HTML: document structure, headings, paragraphs, links,
lists, tables, images with alt text, forms with text, password,
checkbox, radio, select, textarea and submit controls, blockquote,
pre, code, inline emphasis and entities. Layout is block and inline
flow that reflows to the window width, with smooth scrolling.

Supported CSS: element, class, id, descendant and attribute
selectors, external stylesheets, style elements and inline style,
`color`, `background`, `font-size`, `font-weight`, `font-style`,
`text-decoration`, `text-align`, `display` block/inline/inline-block/
none, `width`, `margin`, `padding`, `border` and `line-height`.
Colors accept names, `#rgb`, `#rrggbb` and `rgb()`.

Supported DOM from JavaScript: `document.getElementById`,
`document.querySelector`, `document.createElement`, readable and
writable `document.title`, `document.body`,
`document.addEventListener("DOMContentLoaded", ...)`, element
`textContent`, `innerHTML`, `value`, `tagName`, `className`, `id`,
`querySelector`, `style.color`, `style.backgroundColor`,
`style.fontSize`, `style.fontWeight`, `style.display`,
`addEventListener("click", ...)`, `appendChild`, `setAttribute`,
`getAttribute`, inline `onclick` and `onsubmit` (returning false
cancels the submission), `alert`,
`console.log`, `setTimeout`, `setInterval` and the matching clear
functions. Promises and the job queue run after each script.

Not supported, by design: CSS flexbox and grid layout, positioning,
web fonts, canvas, video, WebGL, service workers, most browser APIs
and heavy modern web applications. Unknown tags render their text,
unknown CSS is ignored, and a failed load shows a clear error page
instead of a blank window.

## Networking

HTTP and HTTPS use the JapOS IPv4 stack and Mbed TLS with certificate
verification against the system CA bundle, the same as `wget`.
Redirects, chunked responses, cookies, form GET and POST and a small
in-memory cache are supported. Downloads are saved to `~/Downloads`
with a desktop notification and the saved path on the clipboard.
For a private test server, set `BROWSER_CA_FILE` to its CA file.
Fetches are synchronous with a timeout, so a slow server pauses the
browser window until it answers.

## Browser features and data

Tabs, back, forward, reload, home, address bar with search and anchor
links that scroll to the named element. The start page is JapSearch,
a local search page shipped in the base system at
`/usr/share/browser/japsearch.html` and opened as
`file:///usr/share/browser/japsearch.html`, so it loads with no
network; its search form sends the query to English Wikipedia.
Bookmarks and persistent history live on the built-in `about:home`
page, linked from JapSearch and reachable from the address bar. Data
lives in `~/.browser` as `history.txt`, `bookmarks.txt` and
`cookies.txt`. Configuration in `/etc/browser/browser.conf` sets
`home=` and `search=` and is preserved by pkg on upgrade; without the
file, the browser defaults to the JapSearch start page. The browser follows the desktop theme
from `/etc/japos.conf`, posts notifications through `gui_notify`,
copies links and text to the shared clipboard, drags links out to
other apps and accepts dropped links and files. Shortcuts: Ctrl+T
new tab, Ctrl+W close tab, Ctrl+L address bar, Ctrl+R reload, Ctrl+D
bookmark, Ctrl+C copy.
