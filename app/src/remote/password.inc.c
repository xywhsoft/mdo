/* The only public handle is the config's random reference. Commit a sealed
 * verifier before replacing the config. Never turn an unreadable verifier
 * into an unprotected listener. Password text is exact UTF-8, without trim. */
#define MDO_SCRAM_ITERATIONS 600000u
typedef struct MdoRemoteVerifier {
    char Salt[45];
    uint8 Stored[32], Server[32];
} MdoRemoteVerifier;

static bool MdoRemoteDigestRead(cstr Text, uint8 Digest[32])
{
    size_t n=0;
    return Text && strlen(Text)==64 && xrtHexDecode(xrtStrView(Text),Digest,32,&n,0) && n==32;
}
static bool MdoRemoteDigestText(const uint8 Digest[32], char Text[65])
{
    size_t n=0;
    Text[64]=0;
    return xrtHexEncode(Digest,32,Text,65,&n,0) && n==64;
}
static bool MdoRemotePasswordValid(cstr Password)
{
    if (!Password || strlen(Password)>512 || !xrtUtf8Valid(xrtStrView(Password),NULL)) return false;
    size_t count=0;
    for (; *Password; Password++) if (((unsigned char)*Password & 0xc0)!=0x80) count++;
    return count>=8;
}
static bool MdoRemoteDerive(cstr Password, MdoRemoteVerifier* Out, bool Create)
{
    uint8 salt[32], salted[32], client[32]; size_t n=0;
    bool ok=MdoRemotePasswordValid(Password) &&
        (Create ? (xrtSecureRandom(salt,32) && xrtBase64Encode(salt,32,Out->Salt,45,&n,NULL) && n==44) :
         (xrtBase64Decode(Out->Salt,44,salt,32,&n,NULL) && n==32)) &&
        xrtPbkdf2Sha256(Password,strlen(Password),salt,32,MDO_SCRAM_ITERATIONS,salted,32) &&
        xrtHmacSha256(salted,32,"Client Key",10,client) && xrtSha256(client,32,Out->Stored) &&
        xrtHmacSha256(salted,32,"Server Key",10,Out->Server);
    Out->Salt[44]=0;
    xrtSecureZero(salted,sizeof(salted)); xrtSecureZero(client,sizeof(client));
    return ok;
}
static void MdoRemotePasswordPath(cstr Ref, char Path[100])
{
    snprintf(Path,100,"data/remote/password-%s.bin",Ref);
}
static bool MdoRemoteVerifierRead(const MdoRemoteConfig* Config,MdoRemoteVerifier* Out)
{
    char path[100],origin[MDO_ACCOUNT_ORIGIN_LIMIT]=""; uint64 iterations=0,owner=0;
    if (!Config->PasswordRef[0]) return true;
    MdoRemotePasswordPath(Config->PasswordRef,path);
    xvalue* v=MdoAccountCredentialRead(path,origin);
    cstr salt=MdoAccountText(v,"salt",44);
    uint8 raw[32]; size_t n=0;
    bool ok=v && !strcmp(origin,MDO_ACCOUNT_SERVICE_ORIGIN) && salt && strlen(salt)==44 &&
        xrtBase64Decode(salt,44,raw,32,&n,NULL) && n==32 &&
        MdoAccountGetUInt(xrtValueObjectGet(v,XRT_STR_LITERAL("iterations")),&iterations) && iterations==MDO_SCRAM_ITERATIONS &&
        MdoAccountGetUInt(xrtValueObjectGet(v,XRT_STR_LITERAL("owner")),&owner) && owner==Config->PasswordOwner &&
        MdoRemoteDigestRead(MdoAccountText(v,"stored_key",64),Out->Stored) &&
        MdoRemoteDigestRead(MdoAccountText(v,"server_key",64),Out->Server);
    if (ok) strcpy(Out->Salt,salt);
    MdoAccountSecretValueRelease(v); return ok;
}
static bool MdoRemoteVerifierWrite(const MdoRemoteConfig* Config,const MdoRemoteVerifier* Keys)
{
    char path[100],stored[65],server[65]; xvalue* v=xrtValueObject();
    MdoRemotePasswordPath(Config->PasswordRef,path);
    bool ok=v && MdoRemoteDigestText(Keys->Stored,stored) && MdoRemoteDigestText(Keys->Server,server) &&
        MdoAccountSetString(v,"salt",Keys->Salt) && MdoAccountSetUInt(v,"iterations",MDO_SCRAM_ITERATIONS) &&
        MdoAccountSetUInt(v,"owner",Config->PasswordOwner) && MdoAccountSetString(v,"stored_key",stored) &&
        MdoAccountSetString(v,"server_key",server) && MdoAccountCredentialWrite(path,MDO_ACCOUNT_SERVICE_ORIGIN,v);
    MdoAccountSecretValueRelease(v); xrtSecureZero(stored,sizeof(stored)); xrtSecureZero(server,sizeof(server));
    return ok;
}
static void MdoRemoteVerifierRemove(cstr Ref)
{
    char path[100];
    if (Ref[0]) { MdoRemotePasswordPath(Ref,path); (void)MdoHomeRemove(path,false); }
}
