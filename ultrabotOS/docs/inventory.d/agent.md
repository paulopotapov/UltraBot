# Edge agent and process supervisor: created resources

| Resource | Where | Cleanup |
| --- | --- | --- |
| Pulled image `ubuntu:24.04` (also used by the device image) | Codespace Docker | `docker rmi ubuntu:24.04` or with the Codespace |
| Test containers `ubt-agent-*` | Codespace Docker | removed by `edge-agent/tests/container_check.sh` itself |
| Build folders and logs `/tmp/ubt-agent/` | Codespace | `rm -r /tmp/ubt-agent` |
| Test folders `/tmp/ubos-agent-*`, `/tmp/ubos-*` | Codespace | removed by the tests; leftovers of killed tests can be deleted |

No package or tool was installed for this part. Compilers, CMake, Ninja, gRPC, Protobuf, SQLite, OpenSSL, libarchive,
nlohmann-json, GoogleTest, cppcheck and clang-tidy were already on the Codespace.
