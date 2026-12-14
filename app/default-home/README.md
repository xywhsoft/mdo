# Built-in home

This tree is the read-only fallback mounted from `mdo.exe`. An external
`mdo-home` overlays it when present. Runtime writes never modify these files.

Only product extensions and defaults belong here. Browser Use is an optional
Windows builtin, disabled on first install. Module ABI examples and
transport fixtures live under `tests/fixtures/`; test helpers inject them into
temporary sites without publishing them to production model contexts.
