# Project conventions

- Format project C++ sources and tests with clang-format using the root .clang-format. Keep a blank line between function and class definitions. Format Python validation scripts with Ruff. Leave third_party sources alone.
- Format Lux scene JSON with two-space indentation and keep arrays of scalar values and nested arrays on one line at any length. Indent arrays that contain objects. Use `python3 scripts/format_lux.py` for existing scenes and follow the same layout in generators.
- Generate Lux scenes with a top-level `scene` array whose objects specify their `type`.
- Run all Cornell box validations at 1024 × 1024, including scheduling checks and reference renders. Use 64 SPP by default and Mitsuba 3 as the validation reference. Use `metal_ad_rgb` in `scripts/render_references.py` and `scalar_rgb` in `scripts/benchmark.py`. Use Mitsuba’s `volpath` integrator for volume references. Leave the variant unspecified for other Mitsuba render commands.
- Leave validation headless by default. Launch tev only when explicitly requested with --tev.
- At each milestone, build Release, run validation/benchmark.py with a fresh stage name on an otherwise idle machine, and report median wall time and peak RSS against PBRT, the prior stage and S5 in benchmarks/README.md. Preserve raw runs and disclose changes in host, settings or binary.
- Record bugs, suspected biases, fixes, evidence and open limitations in HISTORY.md throughout each stage. Review that history and update ROADMAP.md at stage completion.
