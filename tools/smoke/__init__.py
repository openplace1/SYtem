"""import smoke (with tools/ on sys.path) gives the other tools the helpers and sessions of the
smoke tests: the modules here import one another by plain name."""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from suite import *  # noqa: E402,F401,F403
