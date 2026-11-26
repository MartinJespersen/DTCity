# Remaining work

This backlog contains open work and proposals. Implemented behavior is documented
in the [documentation index](README.md); detailed playback extensions are listed
under [unimplemented design](simulation_network_streaming.md#unimplemented-design).

## Release validation

- Run the final Linux test on the work PC.
- Test the Windows and Linux artifacts downloaded from GitHub Actions.
- Review documentation completeness, including the proposed evaluation of
  LLM-generated documentation with Prasad.

## Features and platform support

- Derive the displayed area from the selected scenario. Decide how custom
  geometry should interact with scenario-driven area selection.
- Add a user-facing local-geometry selector and a catalogue of 5-by-5 km geometry
  with connection points. Loading a hard-coded local tileset path already exists.
- Support ARM and macOS.

## Memory and interfaces

- Make debug logging internal to each layer.
- Enforce the chunk-list invariant that item count does not exceed capacity.
- Extend allocator construction support for arrays and initializer lists;
  consider `std::construct_at` and `std::destroy_at`.
- Improve buffer-upload creation and the render interface.
- Improve descriptor-set layout allocation, use, and destruction.
- Improve error handling where `exit_with_error` terminates the application.

## Performance and verification

- Measure event-buffer occupancy and stalls before deciding whether to replace
  the existing two-window prefetch with a ring buffer.
- Define any additional heat-map behavior beyond the existing directed-link
  **Vehicle count** overlay.
- Identify remaining HTTP problems before proposing changes to the shared
  libcurl implementation.
- Review command-buffer availability in asset-worker command pools.
- Review completion tracking for asynchronously loaded assets and draw/compute
  work while keeping resource waits out of the frame update path.
- Identify missing test coverage and add performance checks to the developer
  workflow and GitHub Actions. The incremental-build benchmark already exists.
