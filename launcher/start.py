"""Entry point of the frozen launcher exe (tools/build_launcher.py); a script outside the package keeps its imports absolute."""
import sys

from launcher.app import main

sys.exit(main())
