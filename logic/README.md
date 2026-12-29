# logic

Pure decision code: no OS, no GPU, no I/O (never `<windows.h>` or a vendor SDK). Each rule lives here exactly once; players and back ends pass facts in and call it. Every module has its contract check in `tests/contract`; settings, names and built-in presets are added in their table, nowhere else by hand.

- `status/`: the status out (architecture 2.1): the on-screen status text, its rows and graph model, built from facts a route reads; every route that shows status calls it.
