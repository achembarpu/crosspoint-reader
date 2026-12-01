#!/usr/bin/env python3
"""Keep development versions safe as plugin URL components."""

import importlib.util
from pathlib import Path
from unittest.mock import patch

path = Path(__file__).resolve().parents[1] / "scripts/git_branch.py"
spec = importlib.util.spec_from_file_location("git_branch", path)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

for source, expected in (
    ("dev/picco", "dev-picco"),
    ("feature/name.with-dashes", "feature-name.with-dashes"),
    ("HEAD", "detached"),
    ("///", "unknown"),
):
    with patch.object(module, "run_git_value", return_value=source):
        assert module.get_git_branch("unused") == expected
