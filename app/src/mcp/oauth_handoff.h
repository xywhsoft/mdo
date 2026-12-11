#ifndef MDO_MCP_OAUTH_HANDOFF_H
#define MDO_MCP_OAUTH_HANDOFF_H

#include <xsbase.h>

bool MdoMcpAuthorizationComplete(cstr Server,cstr State,cstr Code,cstr Issuer,cstr Error);
bool MdoMcpAuthorizationHandoffReceive(cstr State,cstr Code,cstr Issuer,cstr Error);
xvalue* MdoMcpAuthorizationHandoff(cstr Action,cstr State,cstr Url);

#endif
