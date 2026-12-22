"""``python -m arlobot.cli`` entry point (mirrors the ``arlo`` console script)."""

from .main import main

if __name__ == "__main__":
    raise SystemExit(main())
