// chat.h - the AI window of the base: requests of the 1C user go through the broker to an AI agent that listens
// (wait_request of the broker), its answers come back here. Main thread only. Source encoding: ASCII.
#ifndef MCP_CHAT_H
#define MCP_CHAT_H

void McpChatInit();    // once, in the main thread: receives the broker's messages for the window
void McpChatShow();    // show the window (created on first use)
void McpChatToggle();  // the badge was clicked
bool McpChatBusy();    // a request is out and not done yet

#endif
