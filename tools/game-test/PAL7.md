# PAL7 DX12: offline recognition for Continue and save 110

Run from the repository root with the same Python/Pillow/NumPy environment used by the previous recorder:

    python -B tools/game-test/pal7_scene.py --image <captured-4k-client-image> --reference <verified-4k-title-image>
    python -B tools/game-test/pal7_scene.py --log <isolated-session-log-suffix>
    python -B tools/game-test/pal7_scene.py --log <game-log> --offset <start-byte-of-this-session>

All three commands only read files. They print a JSON receipt and return 0 on a match or 1 when it was not found. Unreadable input or invalid arguments return 2. The log input must belong to a single session, starting before the save request; an old whole log can contain an unrelated successful load. The result certifies the menu shape or the logged scene, not game process ownership, NR output or the final display path. An input owner can reuse the Python functions without copying the former runner.

The menu matcher is specific to the observed 3840×2160 client layout. It checks the Continue glyph and both of its neighbors at the original offsets, with all three scores at least 0.90. Use the actual PAL7 title frame from the successful old pixel flow as reference (recorded reference SHA-256 c8e7bf7cce2ff9efae04a3847cf2794d4be7eb95267a98b3776a3170f2343897), or an independently confirmed frame from the same layout and language. The three scores are shape similarity, not probabilities. No screenshots or saves are checked into Git.

Evidence: the earlier DX12 pixel workflow at tmp/v090-regression-owner-probe/pixel-prep/run-pal7-fixed-continue-pixels.py used this same menu location and confirmed save 110 followed by map 1001. That run used a protected fixed test state and captured DXGI writebacks after entering the scene. The current reusable helper has software tests; its output on a given old log still depends on using the correct session boundary. The historical Steam acceptance used AppID/PID/creation records without a task-to-launch binding, so this tool has no launch, input or exit actions. It also contains no deployment or DEV setting changes.
