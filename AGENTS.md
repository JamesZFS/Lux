# Project conventions

- Format project C++ sources and tests with clang-format using the root .clang-format. Keep a blank line between function and class definitions. Format Python validation scripts with Ruff. Leave third_party sources alone.
- Run all Cornell box validations at 1024 × 1024, including scheduling checks and PBRT references. Use validation/reference.py as the shared source of the validation resolution.
