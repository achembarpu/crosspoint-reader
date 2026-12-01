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


class Env(dict):
    def __init__(self, name):
        super().__init__(PIOENV=name, PROJECT_DIR="unused")
        self.middleware = None

    def AddBuildMiddleware(self, callback):
        self.middleware = callback


with patch.object(module, "get_base_version", return_value="2.0.0"), \
     patch.object(module, "get_git_branch", return_value="dev-picco"), \
     patch.object(module, "get_git_short_sha", return_value="abcdef1"):
    for name in ("default", "sticky", "x4pro", "x4c", "metalio_eink4", "papermono", "eego_a4", "picco",
                 "picco_heap_diag"):
        env = Env(name)
        module.inject_version(env)
        assert env.middleware is not None, name
    for name in ("gh_release", "picco-gh_release", "picco-gh_release_rc", "simulator_picco", "slim"):
        env = Env(name)
        module.inject_version(env)
        assert env.middleware is None, name
