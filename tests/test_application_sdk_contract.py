"""Every product route must remain reachable from the public SDK directory."""
import re
import sys
import unittest
import shutil
import uuid
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
import application_sdk
import application_contracts

class ApplicationSdkContractTests(unittest.TestCase):
    def test_mcp_availability_and_controller_authorization_have_typed_contracts(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        request,response=application_contracts.contract(rows['product.mcp.availability.by_agent.get'])
        self.assertEqual(set(request['properties']['query']['properties']),{'project'})
        self.assertEqual(response['$defs']['McpAvailability']['type'],'array')
        request,_=application_contracts.contract(rows['product.mcp.by_server.oauth.start_controller.post'])
        self.assertEqual(request['$defs']['McpControllerStartInput']['required'],['controller_origin'])
        request,_=application_contracts.contract(rows['product.mcp.by_server.oauth.complete.post'])
        self.assertTrue(request['$defs']['McpOAuthCompleteInput']['properties']['code']['writeOnly'])
        self.assertNotIn('MdoMcpAuthorizationHandoff',dict(application_sdk.native_symbols(ROOT)))

    def test_project_open_directory_accepts_an_identity_and_empty_body_only(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        schema,_=application_contracts.contract(rows['project.open_directory'])
        self.assertEqual(schema['$defs']['EmptyInput']['properties'],{})
        self.assertFalse(schema['$defs']['EmptyInput']['additionalProperties'])
        self.assertEqual(schema['properties']['query']['properties'],{})
        self.assertEqual(set(schema['properties']['path']['properties']),{'project'})

    def test_workspace_directory_services_cover_paging_locations_and_creation(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        listing,_=application_contracts.contract(rows['workspace.directories.list'])
        self.assertEqual(set(listing['properties']['query']['properties']),{'path','filter','prefix','after','limit'})
        creation,_=application_contracts.contract(rows['workspace.directories.create'])
        self.assertEqual(creation['$defs']['DirectoryCreateInput']['required'],['path','name'])
        self.assertEqual(creation['properties']['query']['properties'],{})
        _,locations=application_contracts.contract(rows['workspace.locations'])
        self.assertIn('DirectoryLocations',locations['$defs'])

    def test_markdown_editor_contract_and_native_memory_capabilities(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        routes=[row for row in rows.values()
                if row['handler']=='MdoApiMemoryCollectionRoute' and row['method']=='PUT']
        self.assertEqual(len(routes),2)
        for row in routes:
            request,_=application_contracts.contract(row)
            body=request['$defs']['MemoryInput']
            self.assertEqual(body['required'],['id','content'])
            self.assertEqual(set(body['properties']),{'id','content'})
        exported=dict(application_sdk.native_symbols(ROOT))
        for name in ('MdoMemoryUpsert','MdoMemoryRemove','MdoMemoryExportDirectory',
                     'MdoMemoryImportDirectory','MdoMcpValidateText'):
            self.assertIn(name,exported)

    def test_model_catalog_routes_describe_read_and_parameter_lookup(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        request,response=application_contracts.contract(rows['product.models.providers.get'])
        self.assertNotIn('body',request['properties'])
        catalog=response['$defs']['ModelProviderCatalog']
        self.assertEqual(catalog['required'],['providers','version','stale'])
        self.assertEqual(catalog['properties']['providers']['type'],'array')
        request,response=application_contracts.contract(rows['product.models.parameters.post'])
        parameters=request['$defs']['ModelParametersInput']
        self.assertEqual(parameters['required'],['provider','models','protocol'])
        self.assertEqual(parameters['properties']['models']['maxItems'],32)
        self.assertIn('refresh_catalog',parameters['properties'])
        self.assertEqual(response['$defs']['ModelParameterCatalog']['required'],['items'])

    def test_generated_sdk_removes_retired_source_headers_and_symbols(self):
        directory=ROOT/'.build'/('sdk-generation-contract-'+uuid.uuid4().hex)
        public=directory/'app/include/mdo';public.mkdir(parents=True)
        base=directory/'include/mdo';base.mkdir(parents=True)
        for name in ('sdk.h','module.h','tool_context.h','workbench.h','agent.h'):(base/name).write_text('/* Minimal generation fixture */\n',encoding='utf-8')
        old=public/'retired.h';old.write_text('bool MdoRetired(void);\n',encoding='utf-8')
        try:
            application_sdk.generate_native(directory)
            target=directory/'app/generated/module-sdk/mdo/native/retired.h'
            self.assertTrue(target.exists())
            fingerprint=directory/'app/generated/application-sdk-fingerprint.inc.h'
            before=fingerprint.read_bytes()
            (base/'tool_context.h').write_text('/* changed tool context contract */',encoding='utf-8')
            application_sdk.generate_native(directory)
            self.assertNotEqual(before,fingerprint.read_bytes())
            old.unlink();(public/'current.h').write_text('bool MdoCurrent(void);\n',encoding='utf-8')
            application_sdk.generate_native(directory)
            self.assertFalse(target.exists())
            self.assertTrue((target.parent/'current.h').exists())
            symbols=(directory/'app/generated/application-native.inc.h').read_text(encoding='utf-8')
            self.assertIn('MdoCurrent',symbols);self.assertNotIn('MdoRetired',symbols)
        finally:
            self.assertEqual(directory.resolve().parent,(ROOT/'.build').resolve())
            shutil.rmtree(directory)

    def test_directory_covers_every_product_route_and_mutation(self):
        records=application_sdk.services(ROOT)
        source=(ROOT/'app/src/api/router.c').read_text(encoding='utf-8')
        source=source[source.index('g_MdoApiRoutes[]'):source.index('static bool MdoApiViewEqualText')]
        paths=set(re.findall(r'"(/api/v1/[^"\n]+)"',source))
        self.assertEqual({r['path'] for r in records},paths)
        self.assertGreater(len(records),200)
        self.assertEqual(len(records),len({r['id'] for r in records}))
        self.assertTrue({'POST','PATCH','PUT','DELETE','GET'}<={r['method'] for r in records})
        self.assertIn('/api/v1/update/install',paths)
        self.assertIn('/api/v1/account/login',paths)
        self.assertIn('/api/v1/device-transfers',paths)

    def test_aliases_are_backed_by_an_actual_product_route(self):
        rows={r['id']:r for r in application_sdk.services(ROOT)}
        for alias,pair in application_sdk.ALIASES.items():
            self.assertEqual((rows[alias]['method'],rows[alias]['path']),pair)

    def test_native_exports_cover_product_api_domains(self):
        symbols=dict(application_sdk.native_symbols(ROOT))
        self.assertGreater(len(symbols),500)
        for name in ('MdoModelClientCreate','MdoAgentSessionCreateWithRuntime','MdoSessionCreate',
                     'MdoSkillCatalogSnapshot','MdoRemoteSnapshot','MdoApprovalOnPermission'):
            self.assertIn(name,symbols)

    def test_every_native_service_has_parameter_discovery_metadata(self):
        names=set()
        for source in (ROOT/'app/src/application').glob('*.c'):
            text=source.read_text(encoding='utf-8')
            for block in re.findall(r'Sdk(?:Builtins|RuntimeMethods|JobMethods|StateMethods|StreamMethods|TerminalMethods|PluginMethods|UiMethods|WorkbenchMethods)\[\]\s*=\s*\{(.*?)\};',text,re.S):
                names.update(re.findall(r'"([a-z]+\.[a-z._]+)"',block))
        self.assertGreater(len(names),50)
        self.assertEqual(names,set(application_sdk.native_contracts()))

    def test_product_contracts_cover_all_routes_with_resolvable_typed_references(self):
        def visit(value,definitions):
            if isinstance(value,dict):
                self.assertTrue(value,'An empty schema conceals the wire contract')
                if '$ref' in value:self.assertIn(value['$ref'].removeprefix('#/$defs/'),definitions)
                for key,child in value.items():
                    # Empty properties/required are valid for a bodyless call.
                    if key not in ('properties','$defs'):visit(child,definitions)
                    elif isinstance(child,dict):
                        for item in child.values():visit(item,definitions)
            elif isinstance(value,list):
                for child in value:visit(child,definitions)
        for row in application_sdk.services(ROOT):
            for schema in application_contracts.contract(row):visit(schema,schema.get('$defs',{}))
        with self.assertRaisesRegex(ValueError,'no SDK contract'):
            application_contracts.contract({'handler':'MdoApiUnknownRoute','path':'/api/v1/new','method':'POST'})

    def test_business_fields_binary_bodies_and_context_fallback_are_described(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        project,_=application_contracts.contract(rows['project.create'])
        self.assertEqual(project['$defs']['ProjectCreateInput']['required'],['id','name'])
        self.assertIn('workspace_root',project['$defs']['ProjectCreateInput']['properties'])
        session,_=application_contracts.contract(rows['session.get'])
        self.assertEqual(session['properties']['path']['required'],[])
        schedule,_=application_contracts.contract(rows['product.schedules.post'])
        self.assertIn('timezone',schedule['$defs']['ScheduleInput']['properties'])
        image,_=application_contracts.contract(rows['product.projects.by_project.sessions.by_session.attachments.post'])
        self.assertIn('body_base64',image['properties']);self.assertNotIn('body',image['properties'])
        queue,_=application_contracts.contract(rows['product.projects.by_project.sessions.by_session.queue.post'])
        self.assertEqual(queue['$defs']['QueueInput']['properties']['priority']['type'],'boolean')
        preview,_=application_contracts.contract(rows['product.session_backups.uploads.by_upload.preview.post'])
        self.assertNotIn('body',preview['properties'])
        account,_=application_contracts.contract(rows['account.logout'])
        self.assertEqual(account['$defs']['EmptyInput']['properties'],{})
        self.assertIn('body',account['required'])

    def test_project_selection_and_directory_distribution_contracts(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        for name in ('product.commands.project.get','product.commands.project.by_command.enabled.post','product.skills.project.by_id.enabled.post'):
            schema,_=application_contracts.contract(rows[name])
            self.assertIn('project',schema['properties']['query']['properties'])
        self.assertNotIn('product.commands.project.by_command.put',rows)
        self.assertNotIn('product.skills.project.by_id.put',rows)
        schema,_=application_contracts.contract(rows['product.ecosystem.post'])
        body=schema['$defs']['EcosystemInput']['properties']
        self.assertIn('task',body);self.assertIn('version_id',body)
        self.assertNotIn('files',body);self.assertNotIn('package',body)
        self.assertFalse(schema['$defs']['EcosystemInput']['additionalProperties'])

    def test_extension_archives_use_file_backed_raw_sdk_bodies(self):
        rows={row['id']:row for row in application_sdk.services(ROOT)}
        upload,_=application_contracts.contract(rows['product.extension_tasks.by_task.chunks.by_offset.put'])
        self.assertIn('body_file',upload['required']);self.assertIn('body_bytes',upload['required'])
        self.assertNotIn('body_base64',upload['properties'])
        download,result=application_contracts.contract(rows['product.extension_tasks.by_task.file.by_offset.get'])
        self.assertIn('response_file',download['required']);self.assertNotIn('base64',result['properties'])
        methods=application_sdk.native_contracts()
        self.assertNotIn('plugin.apply',methods);self.assertNotIn('plugin.rollback',methods)
        self.assertIn('extension.create',methods);self.assertIn('extension.remove',methods)
