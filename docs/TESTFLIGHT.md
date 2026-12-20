# Automatic TestFlight builds

`.github/workflows/testflight.yml` builds the iOS app and uploads it to TestFlight **every Sunday at
10:00 UTC**, and whenever you run it by hand (Actions → TestFlight → Run workflow). A weekly build also
keeps TestFlight's 90-day build expiry from ever catching up with your testers. Build numbers are the UTC
date and time of the build (e.g. `20261220.1003`), so they always increase.

Signing is Xcode's cloud-managed automatic signing, authenticated with an App Store Connect API key: no
certificates or profiles to store, no Match repository.

## One-time setup (for your fork)

1. **App record.** In App Store Connect create the app (Apps → + → New App) with your bundle ID, and change
   `PRODUCT_BUNDLE_IDENTIFIER` / `bundleIdPrefix` in `ios/project.yml` to match (then `cd ios && xcodegen`).
2. **API key.** App Store Connect → Users and Access → Integrations → App Store Connect API → Team Keys →
   **+** (or reuse an existing Admin key, e.g. the one you made for Loop). Access: **Admin** (needed for cloud-managed signing certificates). Download the `.p8` (only possible
   once) and note the **Key ID** and the **Issuer ID** shown above the key list.
3. **Repository secrets** (Settings → Secrets and variables → Actions → New repository secret):

   | Secret | Value |
   |---|---|
   | `FASTLANE_KEY_ID` | the key's Key ID |
   | `FASTLANE_ISSUER_ID` | the Issuer ID |
   | `FASTLANE_KEY` | the full contents of the `.p8` file, including the BEGIN/END lines |
   | `TEAMID` | your Apple Developer Team ID (developer.apple.com → Account → Membership) |

   The names match [Loop's browser build](https://loopkit.github.io/loopdocs/browser/secrets/), so if you
   build Loop with GitHub Actions you can reuse the same key and values (`GH_PAT` and `MATCH_PASSWORD` are not
   needed here). With the GitHub CLI: `gh secret set FASTLANE_KEY < AuthKey_XXXXXXXXXX.p8`, and
   `gh secret set FASTLANE_KEY_ID`, `gh secret set FASTLANE_ISSUER_ID`, `gh secret set TEAMID` (each prompts
   for the value).
4. **Testers.** In App Store Connect → TestFlight, create an internal group with **automatic distribution**
   on, so every new build reaches its testers without clicking. External groups need a build to be
   submitted for beta review the first time.
5. Run the workflow once by hand to check it.

Without the secrets the workflow does nothing (it logs a notice and succeeds), so forks are not affected.

## Notes

- GitHub disables scheduled workflows in a repository that has had no activity for 60 days; the Actions
  tab shows a banner with a button to turn it back on.
- The app version (`MARKETING_VERSION` in `ios/project.yml`) is not bumped automatically; builds accumulate
  under the current version until you change it.
