"""Run in UE Python; uses an isolated /Game/__MCPSourceActorTest fixture."""
import json
import unreal

API = unreal.MassBattleUnitMCPApi
ROOT = '/Game/__MCPSourceActorTest'
SOURCE = ROOT + '/BP_Source'
OUTPUT = ROOT + '/DA_Unit'
MOVED = ROOT + '/Moved/DA_Unit'


def result(text):
    value = json.loads(text)
    assert value.get('success'), value
    return value


def read(path):
    return result(API.mcp_unit_get(path, '{"object":"Health","include_defaults":true}'))['Data']['Health']


def update(source):
    source.update()
    return result(source.get_editor_property('last_report'))


def apply_changes(path, changes):
    response = result(API.mcp_unit_write(path, json.dumps(changes), True))
    assert response['applicable'] and response['asset_path'], response
    return response


def read_group(path, key):
    options = json.dumps({'object': key, 'include_defaults': True})
    return result(API.mcp_unit_get(path, options))['Data'][key]


def check_assignments():
    export = {'export_source': True}
    # BP and Mass disagree. Reasserting the BP value must repair only Current.
    apply_changes(SOURCE, {'Health': {'Maximum': 380}})
    apply_changes(SOURCE, {'Health': {'Current': 100}, 'options': export})
    assert read(OUTPUT)['Current'] == 100 and read(OUTPUT)['Maximum'] == 350
    apply_changes(SOURCE, {'Health': {'Current': 0}, 'options': export})
    for path in (SOURCE, OUTPUT):
        assert read(path)['Current'] == 0
    apply_changes(SOURCE, {'options': export})
    assert read(OUTPUT)['Maximum'] == 380
    for count in (3, 1, 0):
        apply_changes(SOURCE, {'Attack': {'PlaySound': [{} for _ in range(count)]}, 'options': export})
        for path in (SOURCE, OUTPUT):
            assert len(read_group(path, 'Attack')['PlaySound']) == count

    def slots(path):
        return read_group(path, 'AnimShared')['AnimData']

    empty = slots(SOURCE)
    filled = {group: {key: {'X': 5, 'Y': 2, 'Z': 11, 'W': 23} for key in values}
              for group, values in empty.items()}
    assert 'OtherAnimData' in filled and filled['OtherAnimData']
    apply_changes(SOURCE, {'AnimShared': {'AnimData': filled}, 'options': export})
    apply_changes(SOURCE, {'AnimShared': {'AnimData': {'IdleAnimData': {'Anim0': {'X': 0}}}}, 'options': export})
    filled['IdleAnimData']['Anim0']['X'] = 0
    for path in (SOURCE, OUTPUT):
        assert slots(path) == filled
    result(API.mcp_unit_write(SOURCE, json.dumps({'options': {
        **export, 'dry_run': True, 'replace_model': True}}), False))
    assert slots(SOURCE) == filled and slots(OUTPUT) == filled
    apply_changes(SOURCE, {'options': {**export, 'replace_model': True}})
    assert slots(SOURCE) == empty and slots(OUTPUT) == empty
    apply_changes(SOURCE, {'AnimShared': {'AnimData': filled}, 'options': export})
    apply_changes(SOURCE, {'options': {**export, 'replace_model': True},
                           'AnimShared': {'AnimData': {'MoveAnimData': {'Anim0': {'X': 0}}}}})
    empty['MoveAnimData']['Anim0']['X'] = 0
    assert slots(SOURCE) == empty and slots(OUTPUT) == empty
    apply_changes(SOURCE, {'Health': {'Maximum': 350, 'Current': 100}, 'options': {**export, 'replace_model': True}})
    apply_changes(OUTPUT, {'Health': {'Current': 200}})


if not unreal.EditorAssetLibrary.does_asset_exist(SOURCE):
    result(API.mcp_unit_create(json.dumps({
        'asset_type': 'source_actor', 'asset_name': 'BP_Source', 'package_path': ROOT,
        'export_path': OUTPUT, 'unit_data': {'Health': {'Current': 100, 'Maximum': 300}}
    }), True))
    bp = unreal.load_asset(SOURCE)
    source = unreal.get_default_object(bp.generated_class())
    assert source.get_editor_property('exported_unit') is None
    assert update(source)['created']
    assert read(OUTPUT)['Current'] == 100
    apply_changes(OUTPUT, {'Health': {'Current': 200}})
    assert read(OUTPUT)['Maximum'] == 300
    assert read(SOURCE)['Current'] == 100
    assert not update(source)['applied_diff']
    assert read(OUTPUT)['Current'] == 200
    source_export_path = source.get_editor_property('export_path')
    apply_changes(SOURCE, {'Health': {'Maximum': 350}})
    source_health = read(SOURCE)
    assert source_health['Maximum'] == 350
    assert source_health['Current'] == 100
    assert source.get_editor_property('export_path') == source_export_path
    assert read(OUTPUT)['Maximum'] == 300
    invalid = json.loads(API.mcp_unit_write(SOURCE, json.dumps({
        'Health': {'Current': 240, 'UnknownField': 1},
    }), True))
    assert invalid.get('success') is False and 'Health.UnknownField' in json.dumps(invalid), invalid
    assert read(SOURCE) == source_health
    apply_changes(SOURCE, {'options': {'export_source': True}})
    assert read(OUTPUT)['Current'] == 200
    assert read(OUTPUT)['Maximum'] == 350
    check_assignments()
    apply_changes(SOURCE, {'export_path': MOVED, 'options': {'export_source': True}})
    assert source.get_editor_property('exported_unit').get_path_name() == MOVED + '.DA_Unit'
    assert read(MOVED)['Current'] == 200
    apply_changes(SOURCE, {'export_path': '', 'options': {'export_source': True}})
    assert source.get_editor_property('exported_unit').get_path_name() == MOVED + '.DA_Unit'
    listing = result(API.mcp_unit_list(json.dumps({'roots': [ROOT], 'load_fields': False})))
    paths = [row['ObjectPath'] for row in listing['units']]
    assert SOURCE + '.BP_Source' in paths and MOVED + '.DA_Unit' in paths, paths
    unreal.log('SOURCE_ACTOR_PHASE1_OK: create, delta write, rejected fields, export, move, list')
else:
    # Run again in a fresh editor/commandlet to check persisted source baselines.
    bp = unreal.load_asset(SOURCE)
    source = unreal.get_default_object(bp.generated_class())
    assert not update(source)['applied_diff']
    assert read(MOVED)['Current'] == 200
    dependencies = unreal.AssetRegistryHelpers.get_asset_registry().get_dependencies(
        MOVED, unreal.AssetRegistryDependencyOptions(include_hard_package_references=True))
    assert SOURCE not in [str(path) for path in dependencies], dependencies
    apply_changes(SOURCE, {'Health': {'Current': 120}, 'options': {'export_source': True}})
    assert read(MOVED)['Current'] == 120
    # External ownership must block destruction of the pair.
    guard_path = ROOT + '/BP_Guard'
    result(API.mcp_unit_create(json.dumps({'asset_type': 'source_actor', 'unit_path': guard_path}), True))
    guard_bp = unreal.load_asset(guard_path)
    assert unreal.BlueprintEditorLibrary.add_member_variable(guard_bp, 'UnitReference',
        unreal.BlueprintEditorLibrary.get_object_reference_type(unreal.MassBattleAgentConfigDataAsset.static_class()))
    unreal.BlueprintEditorLibrary.compile_blueprint(guard_bp)
    guard = unreal.get_default_object(guard_bp.generated_class())
    guard.set_editor_property('UnitReference', source.get_editor_property('exported_unit'))
    unreal.EditorAssetLibrary.save_loaded_asset(guard_bp, only_if_is_dirty=False)
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous([ROOT], True)
    dry_run = result(API.mcp_unit_delete(SOURCE, '{"mode":"hard","dry_run":true,"delete_exported_unit":true}'))
    assert not dry_run['applicable'], dry_run
    guard.set_editor_property('UnitReference', None)
    unreal.EditorAssetLibrary.save_loaded_asset(guard_bp, only_if_is_dirty=False)
    unreal.AssetRegistryHelpers.get_asset_registry().scan_paths_synchronous([ROOT], True)
    del guard, guard_bp
    result(API.mcp_unit_delete(guard_path, '{"mode":"hard","dry_run":false,"delete_exported_unit":true}'))
    del source, bp
    deleted = result(API.mcp_unit_delete(SOURCE, '{"mode":"hard","dry_run":false,"delete_exported_unit":true}'))
    assert deleted['deleted_count'] == 2, deleted
    assert not unreal.EditorAssetLibrary.does_asset_exist(SOURCE)
    assert not unreal.EditorAssetLibrary.does_asset_exist(MOVED)
    unreal.log('SOURCE_ACTOR_PHASE2_OK: reload, changed source wins, referencers, destroy pair')
