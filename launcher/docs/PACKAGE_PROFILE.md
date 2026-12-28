# Optional HyperOS package-profile advice (Q12)

A port opts in with `app.originalApplicationId`, a literal Android application ID such as
`org.example.port`. Omitted or empty disables this notice. Non-string or invalid IDs are rejected
by tools/launcher.py. Spec also fails closed for malformed assets. This ID is independent of
app.javaPackage and the runtime/rewritten manifest package. Do not derive it from either.

Only an exact runtime Context.getPackageName() match on Xiaomi HyperOS is eligible, using the
existing HyperOs.detected detector. MIUI, renamed APKs and other manufacturers are excluded.
Literal Redmi/POCO manufacturer strings retain the existing detector behavior (excluded);
Redmi/POCO devices reporting Xiaomi are eligible. No port-specific ID is embedded in the base.

The informational dialog appears on icon startup, after renderer failure handling and before
Game Booster/Turbo. It is independent of app.gameModeNotice and hyperos.notice.never.
Not now, Back and outside cancellation consume only this launcher process's offer. Don't show
again writes only package.profile.notice.never in State.CHOICES. No Booster or game setting changes.
All six strings have English, Russian, German, Polish, French, Italian, Spanish and Czech versions.

Open tool opens https://phys-winner.github.io/kekeke/ only after the user presses that button and
the notice is dismissed, using ACTION_VIEW with CATEGORY_BROWSABLE. There is no WebView, APK read,
attachment, upload, download, installation or package-name change performed by this feature.
The device/profile-dependent explanation makes no performance or data-safety guarantee.
Missing/blocked browsers produce a localized error. Opening cancels automatic and pending game
launches. Booster waits for browser pause, resume and focus; Q12 cannot repeat on return.

The startup-dialog reference blocks reentrant initialization, focus and Play callbacks. Continuation
is posted from OnDismiss, never from a Q12 button callback. Bundle saves the queue phase and
pending Booster. Recreation while Q12 or its error is visible deliberately consumes that dialog as
answered (no persistence, browser action or implicit consent); it preserves pending Booster.
Recreation in the browser retains the wait phase. A visible Booster and its checkbox are restored.
Configuration callbacks retain the current dialog. Destroy dismisses without continuing the queue.
The process cycle matches the existing Booster process lifetime. No About toggle was added.

Offline verification: `python tests/test_package_profile.py` and `python tests/test_hyperos.py`.
The new test executes the production helper and extracted Activity handlers on a real JVM,
checks schema/preparation/locales. Port verification also compiles all launcher Java against the installed Android SDK.
Use the port's compile lock when invoking Java compilation. No APK or device test is implied.
