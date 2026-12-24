# Created resources and cleanup inventory

Everything lives in the GitHub Codespace `ultrabotos-96g7xwpxg67g2x767` (4 cores, 16 GB, paid by `paulopotapov`) unless stated.

| Resource | Where | Cleanup |
| --- | --- | --- |
| Codespace `ultrabotOS` | GitHub | `gh codespace delete -c ultrabotos-96g7xwpxg67g2x767` (removes everything below) |
| apt packages: ninja-build tmux postgresql-client-16 libgrpc++-dev protobuf-compiler-grpc libprotobuf-dev protobuf-compiler libsqlite3-dev libssl-dev libarchive-dev nlohmann-json3-dev libgtest-dev libgmock-dev clang-tidy cppcheck linux-tools-common | Codespace | with the Codespace |
| Docker image `alpine` (capability probe) | Codespace | `docker rmi alpine` |
| Git branch `ultrabotOS` (local; its content is published on `main`) | Codespace clone | with the Codespace |
| Temporary SSH key pair | session scratch folder on the user's Mac, public half in the Codespace | deleted at the end of the build |
| apt package `linux-tools-6.8.0-1073-azure` (CPU measurement); `dbus` and `libpango` were upgraded by other installs | Codespace | with the Codespace |
| Test database container `ubt-server-pg` | Codespace Docker | `docker rm -f ubt-server-pg` |
| Test folders and logs `/tmp/ubt-*` | Codespace | `rm -r /tmp/ubt-*` |
| Scope `codespace` on the owner's GitHub CLI login, and the owner's public SSH key in the Codespace (added by `gh`) | GitHub, Codespace | `gh auth refresh -r codespace` once the Codespace is deleted |
| Helper files and copies of the source repositories | session scratch folder on the user's Mac | removed with the session's temporary files |
| Possible download cache left by one `npx prettier` call | `~/.npm/_cacache` on the user's Mac | `npm cache clean --force` |

The details of each part are in [inventory.d](inventory.d/). Nothing was installed as an application on the Mac, and no external service was bought.
