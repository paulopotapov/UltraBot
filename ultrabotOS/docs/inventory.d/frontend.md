# Dashboard: created resources

| Resource | Where | Cleanup |
| --- | --- | --- |
| npm packages pinned in `frontend/package-lock.json` (React 19, Vite 8, TypeScript 6, ESLint 9, Playwright 1.66, axe, Atkinson Hyperlegible fonts) | Codespace, `ultrabotOS/frontend/node_modules/`, git-ignored; npm cache in `~/.npm` | `rm -r ultrabotOS/frontend/node_modules` |
| Playwright browsers `chromium-1260`, `chromium_headless_shell-1260`, `ffmpeg-1013` | Codespace, `~/.cache/ms-playwright` | `rm -r ~/.cache/ms-playwright` |
| apt packages from `npx playwright install --with-deps chromium`: xvfb, browser libraries (libnss3, libgbm1, X11 and Mesa libraries) and fonts (liberation, freefont, noto-color-emoji, unifont, ipafont, wqy-zenhei, tlwg-loma, xfonts). It also upgraded the installed `dbus` and `libpango` packages. Full list: `/var/log/apt/history.log`, 2026-12-23 | Codespace | with the Codespace |
| Build and test output `frontend/dist/`, `frontend/test-results/` | Codespace, git-ignored | `rm -r ultrabotOS/frontend/dist ultrabotOS/frontend/test-results` |
| Test logs and pictures `/tmp/ubt-frontend-*` | Codespace | `rm -r /tmp/ubt-frontend-*` |

The dashboard starts no container and no permanent process. The mocked tests start `vite preview` on port 4173 and stop it
when they end. The mock lives in `frontend/tests/` and is not part of the build.

| Check | Command, in `frontend/` |
| --- | --- |
| Types, lint, build | `npm run lint && npm run build` |
| Mocked browser tests | `npm test` |
| Pictures of every page | `SHOTS=/tmp/ubt-frontend-shots npx playwright test --project=mocked shots` |
| Tests against a real deployment | `UBOS_URL=https://127.0.0.1:8443 UBOS_ADMIN_PASSWORD=... npm run test:live` (optional `UBOS_DEVICE`, default `ubot-001`) |
