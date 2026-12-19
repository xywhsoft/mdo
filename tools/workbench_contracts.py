"""One wire contract for C mdoCall, JS sdk.call and SDK discovery."""
def contracts(add):
    s={'type':'string'};o={'type':'object'};b={'type':'boolean'}
    u={'type':'integer','minimum':0,'maximum':9007199254740991}
    identity={'id':s};revision={**identity,'revision':u}
    terminal_size={'columns':{'type':'integer','minimum':2,'maximum':500},'rows':{'type':'integer','minimum':2,'maximum':300}}
    terminal_control={**identity,'epoch':s,'client':s,'control_token':s,'input_epoch':s}
    add('terminal.capabilities','Read actual PTY support and bounded session/input/output budgets')
    add('terminal.create','Create one PTY with an admission key; a service restart never replays the process',
        {'key':s,'program':s,'args':{'type':'array','items':s,'maxItems':32},'cwd':s,'title':s,**terminal_size},('key',))
    add('terminal.list','List terminal sessions in the original owner/project/session context',output={'type':'array'})
    add('terminal.get','Read a terminal without attaching a writer',identity,('id',))
    add('terminal.attach','Attach a view and optionally acquire or renew its exclusive input lease',
        {**identity,'client':s,'control':b},('id','client'))
    add('terminal.detach','Release only this client input lease; leave the process running',terminal_control,tuple(terminal_control))
    add('terminal.read','Read a bounded output range; overwritten history returns an explicit gap',
        {**identity,'epoch':s,'cursor':u,'limit':{'type':'integer','minimum':1,'maximum':65536},'wait_ms':{'type':'integer','minimum':0,'maximum':1000}},('id',))
    add('terminal.write','Admit ordered input once per lease/sequence; acknowledgement is queue admission, not command completion',
        {**terminal_control,'sequence':u,'text':s,'base64':s},(*terminal_control,'sequence'))
    add('terminal.resize','Resize a controlled PTY', {**terminal_control,**terminal_size},(*terminal_control,*terminal_size))
    add('terminal.close','Explicitly end the owned terminal; hiding/detaching a panel does not close it',
        {**identity,'epoch':s},('id','epoch'))
    add('terminal.release','Release an ended terminal after its I/O drains; never release a running child',identity,('id',))
    add('terminal.prune','Explicitly release this extension owner\'s drained records from unregistered or moved projects; retain creation tombstones')
    comparison={'repository':s,'scope':{'type':'string','enum':['workspace','staged','unstaged','branch','session','turn']},'base':s,'turn':{**u,'minimum':1}}
    add('changes.list','Read a saved reply review or compare Git files without modifying the index',comparison)
    add('changes.baseline','Read the original local session baseline capture receipt; never create or rebase it',{'repository':s})
    add('changes.branches','List local and remote comparison refs',{'repository':s},output={'type':'array'})
    add('changes.diff','Read a bounded page of diff rows with exact line identities and a comparison revision',
        {**comparison,'path':s,'revision':s,'offset':u,'limit':{'type':'integer','minimum':1,'maximum':2000}},('path',))
    add('changes.undo','Restore confirmed direct edits in an immutable turn after checking every current file',
        {'scope':{'type':'string','enum':['turn']},'turn':comparison['turn'],'revision':s,'confirm':b},
        ('scope','turn','revision','confirm'))
    file_path={'path':s,'space':{'type':'string','enum':['workspace','native','home','application']}}
    add('files.directory','Read one directory page; revision detects changed pagination',
        {**file_path,'offset':u,'limit':{'type':'integer','minimum':1,'maximum':1024},'revision':s,'hidden':b},('path',))
    tree_metadata={'type':'object','properties':{'path':s,'revision':s,'type':u,'size':u,'device':u,'identity':u,
        'modified':{'type':'integer'},'changed':{'type':'integer'},'sha256':{'type':'string','pattern':'^[0-9a-f]{64}$'}},
        'required':['path','revision','type','size','device','identity','modified'],'additionalProperties':False}
    tree_revision={'type':'string','pattern':'^t1-[0-9a-f]{64}$','minLength':67,'maxLength':67}
    add('files.tree','Read a complete bounded directory manifest with file hashes, anchored identities and no omitted links or partial results',
        {**file_path,'path':{'type':'string','minLength':1,'maxLength':4096},'revision':tree_revision,
         'max_files':{'type':'integer','minimum':1,'maximum':128},'max_directories':{'type':'integer','minimum':0,'maximum':128},
         'max_depth':{'type':'integer','minimum':0,'maximum':16},'max_bytes':{'type':'integer','minimum':1,'maximum':67108864},
         'max_file_bytes':{'type':'integer','minimum':1,'maximum':33554432}},('path',),
        output={'type':'object','properties':{'format':{'type':'string','enum':['mdo.file-tree.v1']},'revision':tree_revision,
            'root':tree_metadata,'files':{'type':'array','maxItems':128,'items':{**tree_metadata,'required':[*tree_metadata['required'],'sha256']}},
            'directories':{'type':'array','maxItems':128,'items':tree_metadata},
            'file_count':u,'directory_count':u,'total_bytes':u},
            'required':['format','revision','root','files','directories','file_count','directory_count','total_bytes'],'additionalProperties':False})
    add('files.digest','Hash one stable regular file; complete SHA-256 with a bounded read and optional revision precondition',
        {**file_path,'revision':s,'max_bytes':{'type':'integer','minimum':1,'maximum':67108864}},('path',))
    add('files.publish','Publish verified staging bytes as a new hard link in the frozen workspace; no overwrite, source retained',
        {'path':s,'source':s,'source_revision':s,'root_snapshot':s,'size':{'type':'integer','minimum':0,'maximum':67108864},'sha256':s},('path','source','source_revision','root_snapshot','size','sha256'))
    add('files.receive.start','Receive an explicit EOF stream through operation.start; bounded verified staging in the frozen workspace',
        {'handle':s,'root_snapshot':s,'destination':s,'size':{'type':'integer','minimum':0,'maximum':67108864},'sha256':s,
         'timeout_ms':{'type':'integer','minimum':100,'maximum':600000},'idle_timeout_ms':{'type':'integer','minimum':100,'maximum':60000}},('handle','root_snapshot','size','sha256'))
    add('files.receive.publish','Publish a ready receiver once through operation.start; persist destination and original publication identity',{'id':s,'path':s},('id','path'))
    add('files.receive.reconcile','Explicitly verify existing target or staging bytes through operation.start; never create a destination',identity,('id',))
    add('files.receive.get','Read an owned receiver receipt; no stream or file bytes',identity,('id',))
    add('files.receive.list','List retained receivers only in the original task/workspace',output={'type':'array'})
    add('files.receive.release','Discard only the identity-verified inactive staging entry; preserve unknown/replaced files',identity,('id',))
    add('files.search','Bounded recursive filename search; reports incomplete results and never follows directory links',
        {**file_path,'query':s,'hidden':b,'limit':{'type':'integer','minimum':1,'maximum':200}},('path','query'))
    add('files.create','Exclusively create an empty file. Existing entries, including links, are never replaced.',file_path,('path',))
    add('files.inspect','Batch metadata for up to 64 paths, with per-entry errors rather than false deletion reports',
        {'paths':{'type':'array','minItems':1,'maxItems':64,'items':{'type':'string','minLength':1,'maxLength':4096}},'space':file_path['space']},('paths',),output={'type':'array'})
    for action in ('resolve','stat','read','write','mkdir','move','remove'):
        add('files.'+action,'File workbench operation using the same filesystem and revision rules as fs.'+action,
            {**file_path,'offset':u,'limit':{'type':'integer','minimum':1,'maximum':262144},'revision':s,'text':s,'base64':s,'destination':s,'recursive':b,'replace':b,**({'prepare_default':b} if action=='resolve' else {}),**({'exclusive':b} if action=='mkdir' else {})},('path',))
    add('panel.types','List registered panel types',output={'type':'array'})
    add('panel.register','Register an extension-owned panel type; renderer is a built-in adapter or custom JS contribution',
        {'id':s,'title':s,'renderer':{'type':'string','enum':['document','plan','diff','web','browser','surface','editor','custom']},'scope':s,'frontend':s},('id','title','renderer'))
    add('panel.unregister','Remove an owned type and its instances',identity,('id',))
    for name in ('panel.list','browser.list'):
        add(name,'List owned instances, optionally restricted to one explicit UI client',{'client':s},output={'type':'array'})
    add('panel.open','Open or reuse a panel by owner/context/client/type/key',{'type':s,'client':s,'key':s,'title':s,'resource':o,'params':o,'pinned':b,'reveal':s},('type','client'))
    for name in ('panel.get','panel.close','panel.reveal','browser.get','browser.close','browser.result','browser.release','resource.get'):
        add(name,'Operate on an explicit workbench identity; UI actions return receipts',identity,('id',))
    add('panel.update','Update an immutable-context panel with a revision precondition',
        {**revision,'title':s,'resource':o,'params':o,'pinned':b,'view_state':o},('id','revision'))
    for name in ('panel.attach','browser.attach'):
        add(name,'Restore an instance after its previous UI lease expired; never steal a live window',
            {**revision,'client':s},('id','revision','client'))
    for name in ('panel.report','browser.report'):
        add(name,'Report bounded ephemeral UI state for an owned, attached instance. Restarts discard it.',
            {'id':s,'client':s,'value':o},('id','client','value'))
    add('panel.layout.get','Read durable display-window layout',identity,('id',))
    add('panel.layout.put','Atomically save layout up to 128 KiB with a revision precondition',{**revision,'value':o},('id','revision','value'))
    add('resource.list','List owned workbench documents',output={'type':'array'})
    add('resource.put','Create (revision 0) or update a typed resource up to 256 KiB; updates require the bound context',
        {**revision,'title':s,'kind':s,'value':{}},('revision','title','kind','value'))
    add('resource.remove','Remove an owned resource with a revision precondition',revision,('id','revision'))
    add('browser.capabilities','Ask an explicit client for its real browser backend features',{'client':s},('client',))
    add('browser.create','Create an owned browser session; attaching it to a panel starts its native view',{'client':s,'key':s,'url':s,'title':s,'download_policy':{'type':'string','enum':['intercept','native']}},('client',))
    add('browser.popup.admit','Admit one native popup under its exact opener; pending native tickets are ephemeral',{'opener':s,'client':s,'popup':s,'url':s},('opener','client','popup'))
    add('browser.popup.settle','Acknowledge native adoption without recreating a released popup',{'id':s,'client':s,'popup':s},('id','client','popup'))
    add('browser.workspace.lookup','Read the original persisted task directory; optional default preparation review is read-only and never creates a directory',{**identity,'prepare_default':b},('id',))
    add('browser.workspace.adopt','Explicitly fill an empty legacy workspace after reviewing task, browser and physical-root revisions',
        {**revision,'workspace':s,'root_snapshot':s,'session_revision':{'type':'integer','minimum':1},'confirmed':b},('id','revision','workspace','root_snapshot','session_revision','confirmed'))
    add('browser.workspace.prepare','Explicitly prepare and pin only an unbound original task canonical default directory after read-only review',
        {**revision,'workspace':s,'root_snapshot':s,'session_revision':{'type':'integer','minimum':1},'root_exists':b,'confirmed':b},('id','revision','workspace','session_revision','root_exists','confirmed'))
    add('browser.update','Persist the confirmed browser location with a revision precondition',{**revision,'url':s,'title':s},('id','revision'))
    add('browser.command','Queue one browser action for its bound UI. Read browser.result before repeating an uncertain effect.',
        {'id':s,'command':{'type':'string','enum':['navigate','back','forward','reload','stop','state','wait','snapshot','observe','act','navigate_to','wait_for','execute_js','dialog','chooser','upload','download','save_download','capture','screenshot','click','type','scroll','evaluate','takeover','release']},
         'url':s,'selector':s,'text':s,'script':s,'frame':s,'frame_document':s,'world':{'type':'string','enum':['page','isolated']},'x':{'type':'integer'},'y':{'type':'integer'},'timeout_ms':{'type':'integer','minimum':1,'maximum':60000},'control_token':s,'mode':{'type':'string','enum':['readable','interactive','viewport','full_page','element','options']},'limit':{'type':'integer','minimum':1,'maximum':400},'max_bytes':{'type':'integer','minimum':256,'maximum':262144},'dialog':s,'chooser':s,'download':s,'path':s,'root_snapshot':s,'transfer_timeout_ms':{'type':'integer','minimum':1000,'maximum':600000},'download_max_bytes':{'type':'integer','minimum':1,'maximum':67108864},'ticket':s,'confirmed':{'type':'boolean'},'files':{'type':'array','maxItems':16,'items':{'type':'object'}},'accept':{'type':'boolean'},'format':s,'max_width':{'type':'integer'},'max_height':{'type':'integer'},'op':s,'action':s,'until':s,'document':s,'target':{'type':'object'},'destination':{'type':'object'},'choices':{'type':'array','maxItems':32,'items':{'type':'object'}},'offset':{'type':'integer','minimum':0,'maximum':256},'key':s,'checked':{'type':'boolean'},'dx':{'type':'integer'},'dy':{'type':'integer'}},('id','command'))

def generate(root):
    """Convenience APIs remain mechanically identical to the wire directory."""
    import json
    names=[]
    contracts(lambda name,*args,**kwargs:names.append(name))
    header='/* Generated by tools/workbench_contracts.py. Edit the contract source. */\n#ifndef MDO_WORKBENCH_SDK_H\n#define MDO_WORKBENCH_SDK_H\n#include "sdk.h"\n'
    for name in names:
        function='mdo'+''.join(part.capitalize() for part in name.split('.'))
        header+='static inline mdo_result '+function+'(const mdo_sdk_context_v1* C,const xvalue* P,xvalue** R,mdo_error_v1* E)\n{return mdoCall(C,"'+name+'",P,R,E);}\n'
    header+='#endif\n'
    target=root/'include/mdo/workbench.h'
    if not target.exists() or target.read_text(encoding='utf-8')!=header:target.write_text(header,encoding='utf-8')
    tree={}
    for name in names:
        parts=name.split('.');node=tree
        for part in parts[:-1]:node=node.setdefault(part,{})
        node[parts[-1]]=name
    def render(node):
        return 'Object.freeze({'+','.join(json.dumps(key)+':'+(render(value) if isinstance(value,dict) else '(params={},options)=>call('+json.dumps(value)+',params,options)') for key,value in node.items())+'})'
    source='// Generated from the same contracts as <mdo/workbench.h>.\nexport const workbenchServices = call => '+render(tree)+';\n'
    target=root/'app/web/js/api/workbench-services.js'
    if not target.exists() or target.read_text(encoding='utf-8')!=source:target.write_text(source,encoding='utf-8')
