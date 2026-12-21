#ifndef MDO_MODEL_HEADERS_H
#define MDO_MODEL_HEADERS_H

#include "http_url.h"
#include "secrets.h"

/* Used at import, draft verification and discovery. Only the listed variables
 * can read runtime state. Never evaluate provider-supplied code or paths. */
#define MDO_HEADER_LIMIT 32u
#define MDO_HEADER_BYTES 4096u

static cstr MdoHeaderText(const xvalue* Item, cstr Field)
{
    xstrview S;
    return xrtValueGetString(xrtValueObjectGet(Item, xrtStrView(Field)), &S) &&
        S.Size && !memchr(S.Data, 0, S.Size) ? S.Data : NULL;
}

static bool MdoHeaderSame(cstr A, cstr B)
{ return A && B && xrtStrCaseEqual(xrtStrView(A), xrtStrView(B)); }

static bool MdoHeaderSafe(cstr S)
{
    if (!S || !*S || strlen(S) > MDO_HEADER_BYTES) return false;
    for (; *S; ++S) if ((unsigned char)*S < 32u || (unsigned char)*S == 127u) return false;
    return true;
}

static bool MdoHeaderNameValid(cstr Name)
{
    static const char* const Protected[] = {"Host","Content-Length","Content-Type","Accept",
        "Connection","Transfer-Encoding","Keep-Alive","TE","Trailer","Upgrade","Expect",
        "Proxy-Authorization","Proxy-Authenticate","Proxy-Connection","Accept-Encoding"};
    if (!Name || !*Name || strlen(Name) > 128u) return false;
    for (size_t i=0; i<sizeof(Protected)/sizeof(Protected[0]); ++i)
        if (MdoHeaderSame(Name, Protected[i])) return false;
    for (; *Name; ++Name)
        if (!((*Name >= 'a' && *Name <= 'z') || (*Name >= 'A' && *Name <= 'Z') ||
              (*Name >= '0' && *Name <= '9') || strchr("!#$%&'*+-.^_~|`", *Name))) return false;
    return true;
}

static bool MdoHeaderSensitive(cstr Name)
{
    char Lower[129];
    if (!Name || strlen(Name) >= sizeof(Lower)) return true;
    size_t n = 0;
    for (; *Name; ++Name) if (*Name != '-' && *Name != '_') Lower[n++] = (char)tolower((unsigned char)*Name);
    Lower[n] = 0;
    return strstr(Lower,"authorization") || strstr(Lower,"apikey") || strstr(Lower,"token") ||
        strstr(Lower,"secret") || strstr(Lower,"cookie") || strstr(Lower,"password");
}

static const char* const MdoHeaderVariables[] = {
    "app.name","app.version","app.ua","app.platform","app.arch",
    "session.id","request.id","model.id","provider.id","protocol","credential.api_key"
};
#define MDO_HEADER_VARIABLES (sizeof(MdoHeaderVariables)/sizeof(MdoHeaderVariables[0]))

static size_t MdoHeaderVariable(cstr Start, cstr End)
{
    for (size_t i=0; i<MDO_HEADER_VARIABLES; ++i)
        if (strlen(MdoHeaderVariables[i]) == (size_t)(End-Start) &&
            !memcmp(Start,MdoHeaderVariables[i],(size_t)(End-Start))) return i;
    return MDO_HEADER_VARIABLES;
}

static bool MdoHeaderRuleValid(const xvalue* Rule, bool Model)
{
    cstr Name=MdoHeaderText(Rule,"name"), Scope=MdoHeaderText(Rule,"scope");
    cstr Protocol=MdoHeaderText(Rule,"protocol"), Value=MdoHeaderText(Rule,"value");
    cstr Ref=MdoHeaderText(Rule,"secret_ref");
    const xvalue* Enabled=xrtValueObjectGet(Rule,XRT_STR_LITERAL("enabled"));
    bool On=true;
    if (!MdoHeaderNameValid(Name) || (Enabled && !xrtValueGetBool(Enabled,&On)) ||
        xrtValueCount(Rule) != 1u + !!Scope + !!Protocol + !!Enabled + !!Value + !!Ref ||
        (Scope && strcmp(Scope,"all") && strcmp(Scope,"inference") && (Model || strcmp(Scope,"discovery"))) ||
        (Protocol && strcmp(Protocol,"openai-chat-completions") && strcmp(Protocol,"openai-responses") &&
         strcmp(Protocol,"anthropic-messages"))) return false;
    if (!Value && !Ref) return !On;
    if (Ref) return !Value && !MdoHeaderSame(Name,"User-Agent") &&
        MdoSecretReferenceSyntaxValid(xrtStrView(Ref)) && !MdoSearchSecretReference(xrtStrView(Ref)) &&
        (!strncmp(Ref,"env:",4) || !strncmp(Ref,"file:",5) || !strncmp(Ref,"vault:",6));
    if (!MdoHeaderSafe(Value) ||
        (MdoHeaderSensitive(Name) && !strstr(Value,"${credential.api_key}"))) return false;
    for (cstr P=Value; (P=strstr(P,"${")) != NULL; ) {
        cstr End=strchr(P+2,'}');
        if (!End || MdoHeaderVariable(P+2,End) == MDO_HEADER_VARIABLES) return false;
        /* xllm owns a single User-Agent per connection pool. */
        if (MdoHeaderSame(Name,"User-Agent") && strncmp(P+2,"app.",4)) return false;
        if (!Model && (!Scope || strcmp(Scope,"inference")) && !strncmp(P+2,"model.id}",9)) return false;
        P=End+1;
    }
    return true;
}

static bool MdoHeaderOriginEqual(cstr A, cstr B)
{
    if (!A || !B || !MdoHttpUrlValid(xrtStrView(A),true) || !MdoHttpUrlValid(xrtStrView(B),true)) return false;
    size_t X = (size_t)(strstr(A,"://")+3-A), Y = (size_t)(strstr(B,"://")+3-B);
    X += strcspn(A+X,"/?"); Y += strcspn(B+Y,"/?");
    return X==Y && MdoHttpUrlAsciiEqual(A,B,X);
}

static bool MdoHeaderConfigValid(const xvalue* Item, bool Model)
{
    const xvalue* Rows=xrtValueObjectGet(Item,XRT_STR_LITERAL("headers"));
    cstr Auth=MdoHeaderText(Item,"auth_mode"), Field=MdoHeaderText(Item,"auth_header");
    cstr Url=MdoHeaderText(Item,"models_url");
    if ((Rows && (xrtValueType(Rows)!=XVALUE_ARRAY || xrtValueCount(Rows)>MDO_HEADER_LIMIT)) ||
        (!!Auth != !!xrtValueObjectGet(Item,XRT_STR_LITERAL("auth_mode"))) ||
        (!!Field != !!xrtValueObjectGet(Item,XRT_STR_LITERAL("auth_header"))) ||
        (!!Url != !!xrtValueObjectGet(Item,XRT_STR_LITERAL("models_url")))) return false;
    if (Model && (Auth || Field || Url)) return false;
    if (Auth && strcmp(Auth,"auto") && strcmp(Auth,"bearer") && strcmp(Auth,"api-key") &&
        strcmp(Auth,"custom") && strcmp(Auth,"none")) return false;
    if (Field && (!Auth || strcmp(Auth,"api-key") || !MdoHeaderNameValid(Field) ||
        MdoHeaderSame(Field,"User-Agent") || MdoHeaderSame(Field,"anthropic-version"))) return false;
    if (Url) {
        if (strlen(Url)>2048u) return false;
        const xvalue* Endpoints=xrtValueObjectGet(Item,XRT_STR_LITERAL("endpoints"));
        const char* Names[]={"chat_completions","responses","anthropic_messages"};
        for (size_t i=0; i<3; ++i) {
            cstr Endpoint=MdoHeaderText(Endpoints,Names[i]);
            if (Endpoint && !MdoHeaderOriginEqual(Endpoint,Url)) return false;
        }
    }
    for (size_t i=0; i<xrtValueCount(Rows); ++i) {
        const xvalue* Row=xrtValueArrayGet(Rows,i);
        if (!MdoHeaderRuleValid(Row,Model)) return false;
        for (size_t j=0; j<i; ++j) {
            const xvalue* Old=xrtValueArrayGet(Rows,j);
            if (!MdoHeaderSame(MdoHeaderText(Old,"name"),MdoHeaderText(Row,"name"))) continue;
            cstr A=MdoHeaderText(Old,"protocol"), B=MdoHeaderText(Row,"protocol");
            if (A && B && strcmp(A,B)) continue;
            A=MdoHeaderText(Old,"scope"); B=MdoHeaderText(Row,"scope");
            if (!A || !B || !strcmp(A,"all") || !strcmp(B,"all") || !strcmp(A,B)) return false;
        }
    }
    return true;
}
#endif
