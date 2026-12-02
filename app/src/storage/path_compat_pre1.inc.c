/* Legacy imports and manually copied records may still name an old Home.
 * Take ownership of Native; only a missing path with a matching component
 * may be rebound to the current Home. */
static char* MdoPathLegacyRebase(cstr Path, char* Native)
{
    if ( !Native ) return NULL;
    cstr Tail = NULL, Start = Path;
    while ( *Start ) {
        while ( MdoPathSeparator(*Start) ) ++Start;
        cstr End = Start; while ( *End && !MdoPathSeparator(*End) ) ++End;
        if ( (size_t)(End - Start) == 8u ) {
            bool Match = true;
            for ( size_t I = 0; I < 8; ++I ) {
                char C = Start[I];
                if ( C >= 'A' && C <= 'Z' ) C += 'a' - 'A';
                if ( C != "mdo-home"[I] ) Match = false;
            }
            if ( Match ) Tail = *End ? End + 1 : End;
        }
        Start = End;
    }
    if ( !Tail ) return Native;
    xfileinfo Info = {0};
    if ( xrtPathStat(Native, false, &Info) ) return Native;
    const xerror* Error = xrtGetError();
    bool Missing = Error && xrtErrorKind(Error) == XERR_NOT_FOUND;
    xrtClearError();
    if ( !Missing ) return Native;
    char* Relative = xrtStrDup(*Tail ? Tail : ".");
    if ( !Relative ) { xrtFree(Native); return NULL; }
    for ( size_t I = 0; Relative[I]; ++I ) if ( Relative[I] == '\\' ) Relative[I] = '/';
    bool Valid = !strcmp(Relative, ".") || MdoHomePathValid(Relative);
    char* Rebased = Valid ? (!strcmp(Relative, ".") ? xrtStrDup(g_MdoHome.Path) : MdoHomeExternalPath(Relative)) : NULL;
    xrtFree(Relative); xrtFree(Native);
    return Rebased;
}
