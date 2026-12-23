# Created resources and cleanup inventory

Everything lives in the GitHub Codespace `ultrabotos-96g7xwpxg67g2x767` (4 cores, 16 GB, paid by `paulopotapov`) unless stated.

| Resource | Where | Cleanup |
| --- | --- | --- |
| Codespace `ultrabotOS` | GitHub | `gh codespace delete -c ultrabotos-96g7xwpxg67g2x767` (removes everything below) |
| apt packages: ninja-build tmux postgresql-client-16 libgrpc++-dev protobuf-compiler-grpc libprotobuf-dev protobuf-compiler libsqlite3-dev libssl-dev libarchive-dev nlohmann-json3-dev libgtest-dev libgmock-dev clang-tidy cppcheck linux-tools-common | Codespace | with the Codespace |
| Docker image `alpine` (capability probe) | Codespace | `docker rmi alpine` |
| Git branch `ultrabotOS` (local, not pushed) | Codespace clone | with the Codespace |
| Temporary SSH key pair | session scratch folder on the user's Mac, public half in the Codespace | deleted at the end of the build |
