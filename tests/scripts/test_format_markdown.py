#!/usr/bin/env python3
"""Test for scripts/format_markdown.py (CTest `plana_format_markdown_test`): prose is split one sentence per line,
and nothing that would change the rendered document is touched. Standard library only."""

import os
import sys
import unittest

sys.dont_write_bytecode = True
ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import format_markdown  # noqa: E402


class FormatMarkdownTest(unittest.TestCase):
    def test_splits_paragraph_sentences(self):
        text = "First sentence. Second one! Third? 넷째 문장입니다. 다섯째."
        expected = "First sentence.\nSecond one!\nThird?\n넷째 문장입니다.\n다섯째."
        self.assertEqual(format_markdown.format_text(text), expected)

    def test_list_item_sentences_keep_the_item_indent(self):
        text = "- **Rule** (`slug`): Do this. Then that.\n   1. One. Two."
        expected = "- **Rule** (`slug`): Do this.\n  Then that.\n   1. One.\n      Two."
        self.assertEqual(format_markdown.format_text(text), expected)

    def test_quote_sentences_stay_quoted(self):
        self.assertEqual(format_markdown.format_text("> One. Two."), "> One.\n> Two.")

    def test_leaves_code_tables_and_headings(self):
        text = "```\nOne. Two.\n```\n| A. B | C. D |\n# One. Two\n    code. Here"
        self.assertEqual(format_markdown.format_text(text), text)

    def test_no_split_inside_code_links_parentheses_or_after_abbreviations(self):
        for text in (
            "Run `a. B` now.",
            "See [one. Two](x.md) here.",
            "Done (one. Two) here.",
            "Use e.g. Bevy here.",
            "By J. Smith here.",
            "Version 1.2 here.",
            "Lower. case stays.",
        ):
            self.assertEqual(format_markdown.format_text(text), text)

    def test_never_starts_a_new_block(self):
        for text in ("One. - two", "One. 1. Two", "One. # Two", "One. > Two", "One. | Two"):
            self.assertEqual(format_markdown.format_text(text), text)

    def test_repository_documents_are_formatted(self):
        self.assertEqual(format_markdown.main(["--check"]), 0)


if __name__ == "__main__":
    unittest.main()
