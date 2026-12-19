#!/bin/sh
# Starts the CanoScan 8000F app (creates the Python environment on first run).
cd "$(dirname "$0")"
if [ ! -x .venv/bin/python ]; then
    python3 -m venv .venv && .venv/bin/pip install -q -r requirements.txt
fi
if [ ! -f build/libcs8000f_c.dylib ]; then
    cmake -S . -B build && cmake --build build --target cs8000f_c || exit 1
fi
exec .venv/bin/python app/main.py "$@"
