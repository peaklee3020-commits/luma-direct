"""Minimal inline UI symbols. Platform marks identify download targets."""
PATHS = {
    "arrow": "M4 12h16m-6-6 6 6-6 6",
    "external": "M6 18 18 6M7 6h11v11",
    "expand": "M9 4H4v5M15 4h5v5M4 15v5h5m6 0h5v-5",
    "compare": "m8 9-3 3 3 3m8-6 3 3-3 3",
    "monitor": "M4 4h16a2 2 0 0 1 2 2v10a1 1 0 0 1-1 1H3a1 1 0 0 1-1-1V6a2 2 0 0 1 2-2ZM12 17v4m-4 0h8",
    "laptop": "M4 17V6a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v11M1 17h22l-1 2a2 2 0 0 1-2 1H4a2 2 0 0 1-2-1z",
    "phone": "M8 2h8q2 0 2 2v16q0 2-2 2H8q-2 0-2-2V4q0-2 2-2ZM11 18.5h2",
    "tablet": "M6 2h12q2 0 2 2v16q0 2-2 2H6q-2 0-2-2V4q0-2 2-2ZM11 18.5h2",
    "server": "M4 3h16q2 0 2 2v4q0 2-2 2H4q-2 0-2-2V5q0-2 2-2Zm0 10h16q2 0 2 2v4q0 2-2 2H4q-2 0-2-2v-4q0-2 2-2ZM6 7h.1M6 17h.1",
    "branch": "M6 8a3 3 0 1 1 0-6 3 3 0 1 1 0 6Zm0 14a3 3 0 1 1 0-6 3 3 0 1 1 0 6ZM6 8v8m12-8a3 3 0 1 1 0-6 3 3 0 1 1 0 6Zm0 0q0 5-6 5t-6 3",
    "key": "M11 15a7 7 0 1 1 5-5L5 21H2v-4l2-2h3v-3h1ZM16.6 7.4l.3.3",
    "swap": "M3 8h18l-4-4M21 16H3l4 4",
    "sliders": "M3 6h3m4 0h11M3 12h11m4 0h3M3 18h5m4 0h9M10 6a2 2 0 1 0 0 .1ZM18 12a2 2 0 1 0 0 .1ZM12 18a2 2 0 1 0 0 .1Z",
    "globe": "M22 12A10 10 0 1 1 2 12a10 10 0 1 1 20 0ZM2 12h20M12 2c6 4 6 16 0 20-6-4-6-16 0-20Z",
    "search": "M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0zm-2 5 6 6",
    "menu": "M3 6h18M3 12h18M3 18h18",
    "down": "m6 9 6 6 6-6",
    "close": "M5 5l14 14M5 19 19 5",
    "code": "M7 7 2 12l5 5m10-10 5 5-5 5M14 4l-4 16",
    "issue": "M22 12a10 10 0 1 0-20 0 10 10 0 1 0 20 0ZM12 8v5m0 3v.2",
    "copy": "M7 7h14v14H7zM3 16V3h13",
    "check": "m4 12 5 5L20 6",
    "back": "M20 12H4m6-6-6 6 6 6",
}
MARKS = {
    "windows": "M2 3h9.5v8.5H2zm10.6 0H22v8.5h-9.4zM2 12.6h9.5V21H2zm10.6 0H22V21h-9.4z",
    "apple": "M17 1.3c.2 2.6-2 5.1-4.8 5.2C12 4 14.3 1.5 17 1.3Zm3.8 7.2c-3.9 2.5-3.2 7 .5 8.4-.8 2.4-2.8 5.6-4.9 5.6-1.3 0-2.2-.9-3.9-.9-1.6 0-2.7.9-3.9.9-2.2 0-6-5.7-6-10.1 0-3.8 2.5-6.4 5.7-6.4 1.6 0 3 1.2 4.1 1.2 1.5 0 2.5-1.2 4.7-1.2 1.4 0 2.9.7 3.7 2.5Z",
    "github": "M12 1a11.2 11.2 0 0 0-3.6 21.8c.6.1.8-.3.8-.6v-2.1c-3.2.7-3.9-1.3-3.9-1.3-.5-1.4-1.3-1.7-1.3-1.7-1.1-.8.1-.8.1-.8 1.2.1 1.9 1.3 1.9 1.3 1 1.9 2.8 1.3 3.3 1 .1-.8.4-1.3.8-1.6-2.6-.3-5.3-1.3-5.3-5.7 0-1.3.5-2.3 1.2-3.1-.1-.3-.5-1.5.1-3.2 0 0 1-.3 3.2 1.2a11 11 0 0 1 5.8 0C17.3 4.7 18.3 5 18.3 5c.6 1.7.2 2.9.1 3.2.8.8 1.2 1.8 1.2 3.1 0 4.4-2.7 5.4-5.3 5.7.4.4.8 1.1.8 2.1v3.1c0 .3.2.7.8.6A11.2 11.2 0 0 0 12 1Z",
}


def icon(name):
    if name in MARKS:
        mode, path = 'fill="currentColor"', MARKS[name]
    else:
        mode = 'fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"'
        path = PATHS[name]
    return f'<svg class="icon" aria-hidden="true" viewBox="0 0 24 24" {mode}><path d="{path}"/></svg>'
