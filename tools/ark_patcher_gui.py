"""Entry point for the source tree and the frozen Windows executable."""

import sys
from pathlib import Path

if getattr(sys, "frozen", False):
    sys.path.insert(0, str(Path(sys._MEIPASS) / "tools"))

from patcher.portable.app import main  # noqa: E402

if __name__ == "__main__":
    main()
