"""Configure local absolute paths in plugin mcp_config.json for any teammate checkout."""

import json
import sys
from pathlib import Path


def main() -> int:
    tool_root = Path(__file__).resolve().parent
    repo_root = tool_root.parent.parent
    server_script = (tool_root / "server" / "mcp_server.py").resolve()
    plugin_mcp = repo_root / ".agents" / "plugins" / "win-crash-analyzer" / "mcp_config.json"

    config = {
        "mcpServers": {
            "win-crash-mcp": {
                "command": sys.executable.replace("\\", "/"),
                "args": [str(server_script).replace("\\", "/")],
            }
        }
    }

    plugin_mcp.parent.mkdir(parents=True, exist_ok=True)
    plugin_mcp.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")

    print(f"[setup] Updated Antigravity plugin MCP config: {plugin_mcp}")
    print("\n--- Ready-to-paste snippet for ~/.gemini/config/mcp_config.json, Claude Code (.mcp.json), or Cursor ---")
    print(json.dumps(config, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
