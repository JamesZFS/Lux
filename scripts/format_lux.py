"""Format Lux JSON in place with one line per nested value array."""

import argparse
import json
from pathlib import Path


class _NumberToken(str):
    """Keep the original spelling and precision of a parsed JSON number."""


def format_lux(scene):
    """Serialize a scene using two-space indentation and inline value arrays."""

    def is_inline_value(value):
        if isinstance(value, list):
            return all(is_inline_value(item) for item in value)
        return not isinstance(value, dict)

    def encode(value, depth, inline=False):
        indent = "  " * depth
        child_indent = indent + "  "
        if isinstance(value, dict) and value:
            entries = (
                f"{child_indent}{json.dumps(key)}: {encode(item, depth + 1)}"
                for key, item in value.items()
            )
            return "{\n" + ",\n".join(entries) + "\n" + indent + "}"
        if isinstance(value, list):
            if inline or is_inline_value(value):
                return (
                    "["
                    + ", ".join(encode(item, depth, inline=True) for item in value)
                    + "]"
                )
            entries = (child_indent + encode(item, depth + 1) for item in value)
            return "[\n" + ",\n".join(entries) + "\n" + indent + "]"
        if isinstance(value, _NumberToken):
            return str(value)
        return json.dumps(value, allow_nan=False)

    return encode(scene, 0) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", metavar="FILE", nargs="+", type=Path)
    for path in parser.parse_args().files:
        try:
            original = path.read_text(encoding="utf-8")
            scene = json.loads(
                original, parse_float=_NumberToken, parse_int=_NumberToken
            )
            formatted = format_lux(scene)
            if formatted != original:
                path.write_text(formatted, encoding="utf-8")
        except (OSError, ValueError) as error:
            parser.exit(1, f"{path}: {error}\n")


if __name__ == "__main__":
    main()
