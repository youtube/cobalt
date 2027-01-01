# Cobalt project code review style guide

All code submitted to this repository must adhere to the established upstream Chromium style guides.

Primary Reference: When reviewing code, the ultimate source of truth for style, naming conventions, formatting, and best practices resides under the root styleguide/ directory of the repository. Code reviews are expected to observe the relevant style guide for the language in question (e.g., C++, Java).

Note: In the context of these documents, any mention of "Chrome" should be interpreted as "Cobalt".

Cobalt-specific rules: also apply the review rules in /AGENTS.md (build flags, changes to upstream Chromium files, Starboard API versioning, tests and test filters, device constraints, and what is out of scope for review comments).

# Review Scope Exclusion (Backports and Cherry-Picks)

To prevent redundant reviews and streamline the process for necessary maintenance tasks, the following rule must be observed:

Skip Backports/Cherry-Picks: Do not perform a detailed code style review on pull requests (CLs) that are clearly marked as backports or cherry-picks from an already reviewed upstream change.

Rationale: These changes have already received mandatory review in the original source repository. A review of these CLs should focus only on ensuring the successful and correct application of the patch to the target branch.

Identification: Look for common keywords in the CL title, branch name, or description (e.g., backport, cherry-pick, (cr/123456), or reference to the upstream commit hash).

# Mojo Changes

To ensure high-quality Mojo changes, refer to these resources for best practices and common patterns:

*   **Mojo Style Guide**: /docs/mojo_and_services.md#Mojo-Style-Guide
*   **Mojo Common Patterns**: /docs/mojo_best_practices.md
*   **Mojo Testing**: /docs/mojo_testing.md
*   **Mojo Security**: /docs/security/mojo.md

# JNI Zero Best Practices

For JNI (Java Native Interface) code, please adhere to the JNI Zero best practices.

When reviewing pull requests that modify JNI code or use JNI Zero to call between C++ and Java, the changes **must** strictly observe the JNI conversion processes, coding guidelines, and rules documented in the project's dedicated guide: **[JNI Zero Skill Guide (SKILL.md)](/third_party/jni_zero/skills/jni-zero/SKILL.md)**.

*   **JNI Zero**: /third_party/jni_zero/README.md
*   **Android JNI Ownership Best Practices**: /docs/android_jni_ownership_best_practices.md
*   **Android Accessing Cpp Features in Java**: /docs/android_accessing_cpp_features_in_java.md
*   **Android Isolated Splits**: /docs/android_isolated_splits.md
*   **Binary Size Optimization Advice**: /docs/speed/binary_size/optimization_advice.md

# Web IDL Best Practices

For changes involving Web IDL, refer to the following guides for API design principles and Chromium-specific implementation details:

*   **Blink Web IDL Style Guide**: /docs/website/site/blink/webidl/index.md
*   **Chromium IDL Extended Attributes**: /third_party/blink/renderer/bindings/IDLExtendedAttributes.md
*   **Web IDL Interfaces**: /docs/website/site/developers/web-idl-interfaces/index.md

When introducing or modifying Web IDL APIs (i.e. changes in files with idl extensions //third_party/blink), observe the best practices and suggestions of the following documents.

*   **W3C Web Platform Design Principles**: https://www.w3.org/TR/design-principles
*   **W3C Writing Promise-Using Specifications**: https://www.w3.org/2001/tag/doc/promises-guide
*   **Introducing asynchronous JavaScript**: https://developer.mozilla.org/en-US/docs/Learn_web_development/Extensions/Async_JS/Introducing

In particular, it's important to discourage the introduction of new synchronous Web APIs and the associated Sync Mojo patterns. It's also important to encourage using dictionaries for bags of data (either sent or received from the UA) that can easily be extended later on.

# Class comments

Every new added class should have a meaningful class comment, in particular
that should explain:
* The reason for its existence (the "why").
* The expected lifetime and ownership.
* The threading model, in particular whether objects of the class can be used
from any Thread/TaskRunner, or if it's Thread/TaskRunner-affine.

# Feature Gating & Removal (Binary Size Optimization)

When reviewing pull requests that surgically remove, disable, or gate any web API or feature in Cobalt/Chrobalt to optimize binary size, the changes **must** strictly observe the corresponding guidelines:

*   **Surgical Feature Gating**: For general gating of features, custom build flags, IWYU preprocessor rules, targets pruning, C++ integration gating, and exposed binders, follow the guidelines and check the PR audit checklist in **[Surgical Feature Gating Rules](/cobalt/tools/binary_size/surgical_feature_gating_rules.md)**.
*   **Hybrid Feature Removal & Stubbing**: For Blink/Renderer-side component exclusions, Web IDL modularity (Partial IDL patterns), and centralized C++ & V8 stubbing, follow the guidelines and check the PR audit checklist in **[Hybrid Feature Removal Rules](/cobalt/tools/binary_size/hybrid_feature_removal_rules.md)**.

# Web Test Expectations

Cobalt-specific web test expectations belong in `third_party/blink/web_tests/CobaltTestExpectations`, not in the upstream `third_party/blink/web_tests/TestExpectations` file. `TestExpectations` changes on every Chromium roll, so Cobalt edits to it cause roll conflicts.

When a pull request adds or modifies lines in `third_party/blink/web_tests/TestExpectations`:

*   Flag the change and ask the author to move the entries to `CobaltTestExpectations`. This applies in particular to entries for Cobalt-specific tests (e.g. under `wpt_internal/cobalt/`) and entries that reference Cobalt bugs (`b/` bugs).
*   If the author has a reason the entries cannot live in `CobaltTestExpectations`, ask for it to be stated in the pull request description.
*   Do not flag the removal of Cobalt entries from `TestExpectations`, or changes in Chromium rolls and cherry-picks of upstream changes (see Review Scope Exclusion above).
