## Summary

<!-- Describe what this PR changes (e.g., new device profile, protocol fix, capture fixture, docs). -->

## Checklist

- [ ] Host build & CTest pass (`ctest --test-dir build -R "^(psk|adv_probe|spec_set|replay)$" --no-tests=error`)
- [ ] Replay matrix passes (`python3 tools/replay_matrix.py --strict`)
- [ ] Added/updated fixture in `test/fixtures/` (and real `btsnoop`/`.pcap` in `test/captures/` if tested on hardware)
- [ ] No App hooks / proprietary binaries / private credentials included
