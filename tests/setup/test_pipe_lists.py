#!/usr/bin/env python3
"""The list of graphics setups h2nx ships must be read by both tools that use
it. In 1.1.0 its records grew and only one of them followed: no pixel shader
was specialized at build time, and nothing said so. No game files."""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import gen_pipe_list  # noqa: E402
import gen_spec_frag  # noqa: E402

LISTS = ROOT / "nx" / "vk" / "pipelines"


class PipeLists(unittest.TestCase):
    def test_same_record_size_everywhere(self):
        c = (ROOT / "nx/vk/vkr.c").read_text()
        word = lambda name: int(re.search(r"#define %s (\d+)" % name, c)[1])
        size = 8 + word("VKR_SPEC_WORDS") + word("VKR_VSIG_WORDS") + 1
        self.assertEqual((gen_pipe_list.WORDS, gen_spec_frag.WORDS), (size, size))
        self.assertEqual(gen_spec_frag.SPEC_WORDS, word("VKR_SPEC_WORDS"))

    def test_both_read_the_whole_list(self):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run([sys.executable, ROOT / "tools/gen_pipe_list.py", LISTS, t + "/list.h"], check=True)
            listed = int(re.search(r"PIPE_LIST_N (\d+)u", Path(t, "list.h").read_text())[1])
        records = list(gen_spec_frag.records([str(LISTS)]))
        self.assertEqual(len(records), listed)
        self.assertGreater(sum(r[9] == 1 for r in records), 1000)      # with shaders to specialize


if __name__ == "__main__":
    unittest.main()
