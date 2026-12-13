# Kingpin modern build: modding guide

Source of the modder documentation (MkDocs, Material theme). It contains our own writing only: no game data.

    python -m venv .venv
    .venv/Scripts/python -m pip install -r requirements.txt     (Windows; .venv/bin/python on Linux)
    .venv/Scripts/mkdocs build --strict                         (output in site/)
    .venv/Scripts/mkdocs serve                                  (http://127.0.0.1:8000)

Material for MkDocs prints an end-of-life notice. Set `NO_MKDOCS_2_WARNING=1` to hide it.
