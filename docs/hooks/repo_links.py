"""MkDocs hook: rewrites Markdown links that leave docs/ (such as
`../bench/README.md`) into links to the file on GitHub, so they work on the
published site and `mkdocs build --strict` does not reject them."""

import re

REPO_BLOB = "https://github.com/lemonator32/easyc/blob/main/"

# ](../path) or ](../path#anchor), outside code spans is good enough here:
# the docs do not show such links inside code.
_LINK = re.compile(r"\]\(\.\./([^)\s]+)\)")


def on_page_markdown(markdown, page, config, files):
    return _LINK.sub(lambda m: "](" + REPO_BLOB + m.group(1) + ")", markdown)
