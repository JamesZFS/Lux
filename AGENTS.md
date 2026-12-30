# Project conventions

- Format project C++ sources and tests with clang-format using the root .clang-format. Keep a blank line between function and class definitions. Format Python validation scripts with Ruff. Leave third_party sources alone.
- Format Lux scene JSON with two-space indentation and keep arrays of scalar values and nested arrays on one line at any length. Indent arrays that contain objects. Use `python3 scripts/format_lux.py` for existing scenes and follow the same layout in generators.
- Generate Lux scenes with a top-level `scene` array whose objects specify their `type`.
- Run renderer benchmarks and scene validation reports only at the user’s request. The user manages `benchmarks/` and `results/`. Write or update files there only as part of explicitly requested work.
- For requested Cornell box validations, scheduling checks and reference renders, use 1024 × 1024. Use 64 SPP by default and Mitsuba 3 as the validation reference. Use `metal_ad_rgb` in `scripts/render_references.py` and `scalar_rgb` in `scripts/benchmark.py`. Use Mitsuba’s `volpath` integrator for volume references. Leave the variant unspecified for other Mitsuba render commands.
- Leave validation headless by default. Launch tev only when explicitly requested with --tev.
- Create Git commits only when the user explicitly requests one.
