#!/bin/bash
# Claudigotchi hook — maps Claude Code events to ESP32 states via FIFO.
# Receives hook JSON on stdin, writes state JSON to /tmp/claudigotchi.fifo.

FIFO="/tmp/claudigotchi.fifo"

# Exit silently if daemon isn't running
[ -p "$FIFO" ] || exit 0

INPUT=$(cat)
EVENT=$(echo "$INPUT" | jq -r '.hook_event_name // empty')

case "$EVENT" in
    SessionStart)       STATE="idle" ;;
    UserPromptSubmit)   STATE="thinking" ;;
    PreToolUse)         STATE="working" ;;
    PostToolUse)        STATE="working" ;;
    PostToolUseFailure) STATE="error" ;;
    Stop)               STATE="idle" ;;
    Notification)       STATE="waiting" ;;
    SubagentStart)      STATE="excited" ;;
    SubagentStop)       STATE="working" ;;
    *)                  exit 0 ;;
esac

echo "{\"state\":\"$STATE\"}" > "$FIFO"
exit 0
