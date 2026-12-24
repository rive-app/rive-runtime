"""Single source for the rive_*_v1 wasm binding contract.

generate.py projects this table into the public C import header
(include/rive/wasm/rive_bindings_v1.h, the third party contract), the WAMR
NativeSymbol tables with drift checked prototypes (wasm_natives_gen.hpp), and
the AnimaScript std and web import objects. generate.py --check fails when
the generated files drift from this source.
"""

from lane_layout import COMPILER_LANE_KINDS, LANE_KINDS


def u32(name):
    return {'kind': 'u32', 'name': name}


def i32(name):
    return {'kind': 'i32', 'name': name}


def f32(name):
    return {'kind': 'f32', 'name': name}


# Wide counters such as PCM frame clocks, which outgrow u32 within a day.
def f64(name):
    return {'kind': 'f64', 'name': name}


def handle(tag, name=None):
    return {'kind': 'handle', 'tag': tag, 'name': name or tag}


# Wasm validated pointer plus element count; arrives host side translated.
def buf(elem, name, count):
    return {'kind': 'buf', 'elem': elem, 'name': name, 'count': count}


# Same validation but the host writes into it. written names what the return
# says the host wrote, so the web stages nothing in and copies back only that:
# 'whole' all of it when nonzero, 'size' that many elements and 'size_plus_one'
# one less, each only when it fits. Without it the whole buffer crosses both
# ways.
def mutbuf(elem, name, count, written=None):
    return {'kind': 'mutbuf', 'elem': elem, 'name': name, 'count': count,
            'written': written}


# Raw guest address the host validates and translates itself, for pointer
# pairs sharing one count, or for output the host writes straight in.
def addr(elem, name, writes=False):
    return {'kind': 'addr', 'elem': elem, 'name': name, 'writes': writes}


def string(name, count):
    return {'kind': 'str', 'name': name, 'count': count}


# Descriptor struct crossing as pointer plus byte count; u32 and f32 fields
# only, all four bytes, so the layout is identical module and host side. The
# byte count doubles as the struct version: hosts reject anything smaller
# than the fields they know.
def pod(name, fields):
    return {'name': name, 'fields': fields}


def podref(podname, name):
    return {'kind': 'pod', 'pod': podname, 'name': name}


PODS = [
    # The Text builtin's box settings, one struct so the op stays inside the
    # argument budget. align 3 and 4 are start and end, direction 0 detects.
    pod('text_layout_desc', [
        u32('sizing'),
        u32('overflow'),
        u32('align'),
        u32('wrap'),
        u32('wordBreak'),
        u32('origin'),
        u32('direction'),
        f32('maxWidth'),
        f32('maxHeight'),
        f32('paragraphSpacing'),
    ]),
    pod('gpu_texture_desc', [
        u32('width'),
        u32('height'),
        u32('depthOrArrayLayers'),
        u32('format'),
        u32('textureType'),
        u32('renderTarget'),
        u32('numMipmaps'),
        u32('sampleCount'),
        u32('storageBinding'),
    ]),
    pod('gpu_texture_upload', [
        u32('bytesPerRow'),
        u32('rowsPerImage'),
        u32('mipLevel'),
        u32('layer'),
        u32('x'),
        u32('y'),
        u32('z'),
        u32('width'),
        u32('height'),
        u32('depth'),
    ]),
    pod('gpu_texture_copy', [
        u32('sourceMipLevel'),
        u32('sourceX'),
        u32('sourceY'),
        u32('sourceZ'),
        u32('destinationMipLevel'),
        u32('destinationX'),
        u32('destinationY'),
        u32('destinationZ'),
        u32('width'),
        u32('height'),
        u32('depthOrArrayLayers'),
    ]),
    pod('gpu_texture_buffer_copy', [
        u32('mipLevel'),
        u32('x'),
        u32('y'),
        u32('z'),
        u32('width'),
        u32('height'),
        u32('depthOrArrayLayers'),
        u32('bufferOffset'),
        u32('bytesPerRow'),
        u32('rowsPerImage'),
    ]),
    pod('gpu_sampler_desc', [
        u32('minFilter'),
        u32('magFilter'),
        u32('mipmapFilter'),
        u32('wrapU'),
        u32('wrapV'),
        u32('wrapW'),
        u32('compare'),
        f32('minLod'),
        f32('maxLod'),
        u32('maxAnisotropy'),
    ]),
    pod('gpu_texture_view_desc', [
        u32('dimension'),
        u32('aspect'),
        u32('baseMipLevel'),
        u32('mipCount'),
        u32('baseLayer'),
        u32('layerCount'),
    ]),
    # Array element pods cross via buf() with a byte count; the count must be
    # an exact multiple of the struct size.
    pod('gpu_bind_group_layout_entry', [
        u32('binding'),
        u32('kind'),
        u32('visibility'),
        u32('hasDynamicOffset'),
        u32('textureViewDim'),
        u32('textureSampleType'),
        u32('textureMultisampled'),
        u32('minBindingSize'),
        u32('nativeSlotVS'),
        u32('nativeSlotFS'),
        u32('nativeSlotCS'),
        u32('samplerNonFiltering'),
    ]),
    pod('gpu_bind_group_ubo', [
        u32('slot'),
        u32('buffer'),
        u32('offset'),
        u32('size'),
    ]),
    pod('gpu_bind_group_texture', [
        u32('slot'),
        u32('view'),
    ]),
    pod('gpu_bind_group_sampler', [
        u32('slot'),
        u32('sampler'),
    ]),
    pod('gpu_color_target', [
        u32('format'),
        u32('blendEnabled'),
        u32('srcColor'),
        u32('dstColor'),
        u32('colorOp'),
        u32('srcAlpha'),
        u32('dstAlpha'),
        u32('alphaOp'),
        u32('writeMask'),
    ]),
    pod('gpu_vertex_buffer_layout', [
        u32('stride'),
        u32('stepMode'),
        u32('attributeCount'),
    ]),
    pod('gpu_vertex_attribute', [
        u32('format'),
        u32('offset'),
        u32('shaderSlot'),
    ]),
    pod('gpu_pass_color_attachment', [
        u32('view'),
        u32('resolveTarget'),
        u32('loadOp'),
        u32('storeOp'),
        f32('clearR'),
        f32('clearG'),
        f32('clearB'),
        f32('clearA'),
    ]),
    pod('gpu_pass_desc', [
        u32('colorCount'),
        u32('depthView'),
        u32('depthLoadOp'),
        u32('depthStoreOp'),
        f32('depthClearValue'),
        u32('stencilLoadOp'),
        u32('stencilStoreOp'),
        u32('stencilClearValue'),
        u32('labelSize'),
        u32('multiview'),
        # One per color attachment, all ones for none. Here and not in the
        # attachment, whose size hosts before depth slices check.
        u32('depthSlice0'),
        u32('depthSlice1'),
        u32('depthSlice2'),
        u32('depthSlice3'),
    ]),
    # Counts slice the op's blob in field order: uniform buffers, textures,
    # samplers, then storage buffers, which take the uniform buffer's struct.
    pod('gpu_bind_group_desc', [
        u32('layout'),
        u32('uboCount'),
        u32('textureCount'),
        u32('samplerCount'),
        u32('storageCount'),
    ]),
    # Sizes and counts slice the op's blob in field order: vertex entry
    # string, fragment entry string, color targets, vertex buffer layouts,
    # their attributes (concatenated in layout order), then bind group layout
    # handles as u32s (0 = null group).
    pod('gpu_pipeline_desc', [
        u32('vertexModule'),
        u32('fragmentModule'),
        u32('vertexEntrySize'),
        u32('fragmentEntrySize'),
        u32('colorCount'),
        u32('vertexBufferCount'),
        u32('attributeCount'),
        u32('bindGroupLayoutCount'),
        u32('topology'),
        u32('indexFormat'),
        u32('cullMode'),
        u32('winding'),
        u32('depthFormat'),
        u32('depthCompare'),
        u32('depthWriteEnabled'),
        u32('depthBias'),
        f32('depthBiasSlopeScale'),
        f32('depthBiasClamp'),
        u32('stencilFrontCompare'),
        u32('stencilFrontFailOp'),
        u32('stencilFrontDepthFailOp'),
        u32('stencilFrontPassOp'),
        u32('stencilBackCompare'),
        u32('stencilBackFailOp'),
        u32('stencilBackDepthFailOp'),
        u32('stencilBackPassOp'),
        u32('stencilReadMask'),
        u32('stencilWriteMask'),
        u32('sampleCount'),
        u32('unclippedDepth'),
        u32('multiview'),
    ]),
]


LANES = tuple(kind for kind, _, _ in LANE_KINDS)
# Every lane kind the compiler knows, the runtime's first.
ALL_LANES = LANES + tuple(COMPILER_LANE_KINDS)


def op(name, params=(), ret=None, guard=None, boot=None,
       web_js=None, lanes=None, lane_refusal=None):
    # guard: the host only carries the op when this macro is defined. Modules
    # import what they call, so one that never calls it links anywhere.
    # boot: the op traps and module start can reach it, before the exec env
    # carries the vm, so the WAMR wrapper resolves the booting one. With no
    # vm at all it traps with this text.
    # web_js: the page answers the op itself; the expression goes straight
    # into the web import object, so the call never enters librive.
    # lanes: the lane kinds that may import it, in place of its namespace's;
    # lane_refusal finishes "<kind> code ..." for the rest.
    return {'name': name, 'params': list(params), 'ret': ret,
            'guard': guard, 'boot': boot, 'web_js': web_js, 'lanes': lanes,
            'lane_refusal': lane_refusal}


def ns(module, short, ops, lanes=(), boots=False, as_class=True):
    # lanes: the lane kinds whose modules may import its ops. A lane module
    # runs without a VM, so most namespaces allow none.
    # boots: a module's top level may call its ops, which resolve the booting
    # vm as boot does, without trapping when there is none.
    # as_class: natives.as wraps its ops in a class. Every class there takes a
    # runtime id, so a new one changes the bytes of every module importing it.
    for each in ops if boots else ():
        each['boot'] = each['boot'] or True
    return {'module': module, 'short': short, 'ops': ops, 'lanes': lanes,
            'as_class': as_class}


# The bits rive_rt_v1.features answers, which rive/runtime.as's enum Feature
# names; only append, so a bit keeps its meaning.
FEATURES = [
    'parallelCalls',
    'identity',
    'hostArtboard',
    'transitionArtboard',
    # Bytes and Vector inputs: records that ship packed, a buffer input,
    # a Vector input or field.
    'packedInputs',
    # Head mounted hosts: rive/xr and Context.xrViews.
    'xr',
    'ffi',
    # Context.requestPointerLock, and a hosted artboard's lock.
    'pointerLock',
]
HOST_FEATURES = (1 << len(FEATURES)) - 1


NAMESPACES = [
    ns('rive_rt_v1', 'rt', [
        op('log', [i32('level'), string('message', 'length')]),
        op('mark_needs_update', [handle('object')]),
        # Context.requestPointerLock, from a pointer handler: nonzero when
        # the host was asked, and host_obj_pointer_lock_change brings its
        # answer.
        op('request_pointer_lock', [handle('object'), u32('unadjusted')],
           ret='u32'),
        op('exit_pointer_lock', [handle('object')]),
        # Raised by the module's fuel checks when the execution budget
        # passes; the host prints the timeout and traps the op.
        op('budget_exceeded', [u32('ms')], boot='execution exceeded timeout'),
        # A script's throw hands over its message just before it traps, so
        # the trap reports what was thrown.
        op('error', [string('message', 'length')], boot='script threw'),
        # Milliseconds. now is monotonic and times the execution budget and
        # os.clock; date_now is the wall clock since the epoch, for os.time.
        op('now', ret='f64', boot=True, web_js='performance.now()',
           lanes=('job', 'worker')),
        op('date_now', ret='f64', web_js='Date.now()'),
        # 32 bits from the system's random source, which a script's seeded
        # Math.random cannot repeat, for ids that must differ every run.
        op('random', ret='u32',
           web_js='crypto.getRandomValues(new Uint32Array(1))[0]'),
        # The FEATURES bits this host has.
        op('features', ret='u32', boot=True,
           web_js='0x%x' % HOST_FEATURES),
        # Line probes a debug bake plants: function entry and exit keep a
        # shadow call stack, and each line asks whether to stop. line
        # returns nonzero when it did, so the module re-arms its budget.
        op('debug_enter', [u32('func'), u32('line')]),
        op('debug_line', [u32('line')], ret='u32'),
        op('debug_leave'),
        # os.date local time at an epoch: the host's UTC offset in seconds,
        # signed, crossing as i32 bits; whether daylight saving is in
        # effect; the zone name under the retrying length contract.
        op('utc_offset', [f64('epochSeconds')], ret='u32'),
        op('is_dst', [f64('epochSeconds')], ret='u32'),
        op('zone_name', [f64('epochSeconds'),
                         mutbuf('char', 'buffer', 'capacity')],
           ret='u32'),
        # Context.arg: a value the host gave the run under name, with the
        # retrying length contract, or 0xffffffff when it gave none.
        op('arg', [string('name', 'nameLength'),
                   mutbuf('char', 'buffer', 'capacity')],
           ret='u32', boot=True),
        # The frame collector's long idle free chunks: the host gives their
        # pages back to the system, which a browser cannot.
        op('release_pages', [u32('start'), u32('length')],
           web_js='undefined'),
    ]),
    # Data binding tracer: numbers only; more property types, listeners, and
    # the valueChanged callback channel land with the properties namespace.
    ns('rive_data_v1', 'data', [
        op('view_model', [handle('object')], ret='u32'),
        # context:rootViewModel(): the data context's root instance.
        op('root_view_model', [handle('object')], ret='u32'),
        # context:globalViewModel(name): resolved through the object's file
        # and data context like the Luau lane.
        op('global_view_model', [handle('object'),
                                 string('name', 'nameLength')], ret='u32'),
        # Newline-joined names with the retrying length contract.
        op('global_view_model_names', [
            handle('object'),
            mutbuf('char', 'buffer', 'capacity'),
        ], ret='u32'),
        # context:dataContext() and the DataContext surface.
        op('context', [handle('object')], ret='u32'),
        op('context_parent', [handle('dataContext')], ret='u32'),
        op('context_view_model', [handle('dataContext')], ret='u32'),
        op('context_release', [handle('dataContext')]),
        # 1 when both handles wrap the same data context.
        op('context_equal', [handle('a'), handle('b')], ret='u32'),
        # The data context's stable id, to hash it by; 0 for a stale handle.
        op('context_identity', [handle('dataContext')], ret='u32'),
        # The Data global: constructors over the file's view models. Empty
        # template means a default instance.
        op('has_view_model', [string('name', 'nameLength')], ret='u32'),
        op('new_view_model', [string('name', 'nameLength'),
                              string('templateName', 'templateLength')],
           ret='u32'),
        op('vmi_release', [handle('vmi')]),
        op('vmi_number', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        op('vmi_boolean', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        op('vmi_string', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        op('vmi_trigger', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        op('vmi_color', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        op('vmi_view_model', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        # Dynamic vm.name reads: kindOut[0] receives the DataPropertyWire
        # kind, kindOut[1] the symbol list index value when that is the kind.
        op('vmi_property', [handle('vmi'), string('name', 'length'),
                            mutbuf('uint32_t', 'kindOut', 'kindCount')],
           ret='u32'),
        # vm:instance(name?): a fresh instance of the same view model; empty
        # name means the default instance.
        op('vmi_instance', [handle('vmi'), string('name', 'nameLength')],
           ret='u32'),
        # vm:getIndex(); ~0u when the instance carries no symbol list index.
        op('vmi_symbol_index', [handle('vmi')], ret='u32'),
        # __eq: both handles wrap the same core instance.
        op('vmi_equal', [handle('a'), handle('b')], ret='u32'),
        # The core instance's stable id, the same through every handle of it
        # and no other's; 0 only for a stale handle.
        op('vmi_identity', [handle('vmi')], ret='u32'),
        # The property's .value: the referenced instance as a new vmi handle.
        op('view_model_get', [handle('property')], ret='u32'),
        op('vmi_list', [handle('vmi'), string('name', 'length')], ret='u32'),
        op('vmi_enum', [handle('vmi'), string('name', 'length')], ret='u32'),
        op('vmi_image', [handle('vmi'), string('name', 'length')], ret='u32'),
        op('vmi_font', [handle('vmi'), string('name', 'length')], ret='u32'),
        op('vmi_blob', [handle('vmi'), string('name', 'length')], ret='u32'),
        # Artboard properties; 0 on hosts built without fetch() support,
        # like the Luau lane's getArtboard.
        op('vmi_artboard', [handle('vmi'), string('name', 'length')],
           ret='u32'),
        # The property's image as a rive_image_v1 handle, resolved through
        # the instance's embedded asset or the file registry; 0 when none.
        op('image_get', [handle('property')], ret='u32'),
        op('image_set', [handle('property'), handle('image')]),
        # Fonts cross as opaque handles: the module has no font surface, so
        # the value only round trips through get/set.
        op('font_get', [handle('property')], ret='u32'),
        op('font_set', [handle('property'), handle('font')]),
        op('font_release', [handle('font')]),
        # 1 when a blob resolves, including a zero byte runtime-set blob;
        # distinguishes nil from empty since blob_get returns 0 for both.
        op('blob_present', [handle('property')], ret='u32'),
        op('blob_get', [handle('property'),
                        mutbuf('uint8_t', 'buffer', 'capacity')], ret='u32'),
        # The bytes copied from offset, as many as out holds.
        op('blob_read', [handle('property'), u32('offset'),
                         mutbuf('uint8_t', 'out', 'outByteCount',
                                written='size')], ret='u32'),
        op('blob_name', [handle('property'),
                         mutbuf('char', 'buffer', 'capacity')], ret='u32'),
        op('blob_set', [handle('property'),
                        buf('uint8_t', 'bytes', 'byteCount')]),
        op('blob_clear', [handle('property')]),
        # Marks the blob the property holds now as the one the module's copy
        # of its bytes came from.
        op('blob_seen', [handle('property')]),
        # 0 while the property holds the bytes this handle last marked with
        # blob_seen, 1 once it does not, 2 when it names no blob property.
        op('blob_changed', [handle('property')], ret='u32'),
        # The bindable artboard the property holds, as a rive_file_v1
        # bindable handle; 0 while it names one of the host file's own
        # artboards, or none.
        op('artboard_get', [handle('property')], ret='u32'),
        # Binds the bindable's own view model instance and then the
        # artboard, as the Luau lane's setter does; 0 clears both.
        op('artboard_set', [handle('property'), handle('bindable')]),
        # Same retrying length contract as string_get; the value is the
        # current key resolved through the property's data enum.
        op('enum_get', [handle('property'),
                        mutbuf('char', 'buffer', 'capacity')], ret='u32'),
        op('enum_set', [handle('property'), string('value', 'length')]),
        # enum:values(): newline-joined keys with the retrying contract.
        op('enum_values', [handle('property'),
                           mutbuf('char', 'buffer', 'capacity')], ret='u32'),
        op('prop_release', [handle('property')]),
        # 1 when both handles wrap the same property of the same instance.
        op('prop_equal', [handle('a'), handle('b')], ret='u32'),
        # A number every handle of the same property of the same instance
        # answers, to hash it by; 0 for a stale handle.
        op('prop_identity', [handle('property')], ret='u32'),
        op('trigger_fire', [handle('property')]),
        op('list_length', [handle('property')], ret='u32'),
        op('list_push', [handle('property'), handle('vmi')]),
        # Removed ends return the item's instance as a new vmi handle, 0 when
        # empty.
        op('list_pop', [handle('property')], ret='u32'),
        op('list_shift', [handle('property')], ret='u32'),
        op('list_clear', [handle('property')]),
        # Indices are zero based on the wire; the module owns the script's
        # one based convention and range errors.
        op('list_swap', [handle('property'), u32('index1'), u32('index2')]),
        op('list_insert', [handle('property'), handle('vmi'), u32('index')]),
        op('list_remove', [handle('property'), handle('vmi')]),
        op('list_remove_at', [handle('property'), u32('index')]),
        op('list_remove_all_of', [handle('property'), handle('vmi')]),
        # list[i]: the item's instance as a new vmi handle, 0 out of range.
        op('list_get', [handle('property'), u32('index')], ret='u32'),
        op('view_model_set', [handle('property'), handle('vmi')]),
        op('color_get', [handle('property')], ret='u32'),
        op('color_set', [handle('property'), u32('value')]),
        op('number_get', [handle('property')], ret='f32'),
        op('number_set', [handle('property'), f32('value')]),
        op('boolean_get', [handle('property')], ret='u32'),
        op('boolean_set', [handle('property'), u32('value')]),
        # Returns the full byte length; copies what fits, callers retry with
        # a larger buffer when truncated.
        op('string_get', [handle('property'),
                          mutbuf('char', 'buffer', 'capacity')], ret='u32'),
        # ~0 while the value matches the last string_get on this handle,
        # else its byte length, so a module can keep its copy.
        op('string_changed', [handle('property')], ret='u32'),
        op('string_set', [handle('property'), string('value', 'length')]),
        # Value change delivery: the host calls the module's exported
        # host_data_value_changed(token) whenever a watched property's value
        # changes.
        op('watch', [handle('property'), u32('token')]),
        op('unwatch', [handle('property')]),
        # The converted value produced inside host_obj_data_convert, written
        # into the ScriptDataResult the pending callDataConvert points at;
        # kind values are DataConvertWire's.
        op('convert_result', [
            u32('kind'),
            f32('number'),
            u32('booleanValue'),
            u32('color'),
            string('value', 'length'),
        ]),
    ]),
    # Artboard inputs: the host owns the instance (and its state machine and
    # bound view model); the module's Artboard userdata mirrors the Luau
    # lane's surface over these ops.
    ns('rive_artboard_v1', 'artboard', [
        op('release', [handle('artboard')]),
        op('advance', [handle('artboard'), f32('seconds')], ret='u32'),
        op('update', [handle('artboard')]),
        op('draw', [handle('artboard'), handle('renderer')]),
        # Has the artboard's scripts draw a headset's views, and tells them
        # of a session change, for one a script owns and so the host never
        # reaches.
        op('xr_draw', [handle('artboard')]),
        op('xr_session_changed', [handle('artboard')]),
        # vmi 0 auto-creates the clone's instance like the Luau lane.
        op('instance', [handle('artboard'), handle('vmi')], ret='u32'),
        # The bound view model instance as a new vmi handle.
        op('data', [handle('artboard')], ret='u32'),
        op('width', [handle('artboard')], ret='f32'),
        op('height', [handle('artboard')], ret='f32'),
        op('set_width', [handle('artboard'), f32('value')]),
        op('set_height', [handle('artboard'), f32('value')]),
        op('frame_origin', [handle('artboard')], ret='u32'),
        op('set_frame_origin', [handle('artboard'), u32('value')]),
        # minX, minY, maxX, maxY.
        op('bounds', [handle('artboard'), mutbuf('float', 'out', 'outCount')]),
        # The pointer lock of what the artboard holds: whether the script's
        # host gave it, and taking it back.
        op('pointer_locked', [handle('artboard')], ret='u32'),
        op('exit_pointer_lock', [handle('artboard')]),
        # kind is ArtboardWire's pointer kind; returns the HitResult, 0 when
        # the artboard has no state machine.
        op('pointer_event', [
            handle('artboard'),
            u32('kind'),
            u32('pointerId'),
            f32('x'),
            f32('y'),
        ], ret='u32'),
        # phase is ScrollPhase; returns the HitResult like pointer_event.
        op('scroll_event', [
            handle('artboard'),
            u32('pointerId'),
            f32('x'),
            f32('y'),
            f32('dx'),
            f32('dy'),
            u32('phase'),
            u32('precise'),
            f32('timeStamp'),
        ], ret='u32'),
        # artboard:gamepad*: a GamepadWire payload with its button and axis
        # floats; returns how many scripted drawables took the event.
        op('gamepad_event', [handle('artboard'),
                             buf('uint8_t', 'payload', 'byteCount')],
           ret='u32'),
        # artboard:keyboardEvent: key is rive::Key, modifiers KeyModifiers
        # bits; returns 1 when the artboard's focused control took it.
        op('keyboard_event', [
            handle('artboard'),
            u32('key'),
            u32('modifiers'),
            u32('isPressed'),
            u32('isRepeat'),
        ], ret='u32'),
        # artboard:textEvent: UTF-8 text for the focused text input; returns
        # 1 when it was taken.
        op('text_event', [handle('artboard'), string('text', 'length')],
           ret='u32'),
        # A handle on the lane the artboard runs on, as rive_file_v1.lane
        # gives one: the main lane unless its file was decoded onto another.
        op('lane', [handle('artboard')], ret='u32'),
        # The global view model instance called `name` that the artboard's
        # own scripts reach, a viewModelInstance handle; 0 for none.
        op('global_view_model', [handle('artboard'), string('name', 'length')],
           ret='u32'),
        op('animation', [handle('artboard'), string('name', 'length')],
           ret='u32'),
        op('animation_release', [handle('animation')]),
        op('animation_duration', [handle('animation')], ret='f32'),
        op('animation_advance', [handle('animation'), f32('seconds')],
           ret='u32'),
        # mode is ArtboardWire's time mode (seconds/frames/percentage).
        op('animation_set_time', [
            handle('animation'),
            f32('value'),
            u32('mode'),
        ]),
        # artboard:addToPath: appends the visible shapes into a host path.
        op('add_to_path', [handle('artboard'), handle('path'), f32('xx'),
                           f32('xy'), f32('yx'), f32('yy'), f32('tx'),
                           f32('ty')]),
        op('node', [handle('artboard'), string('name', 'length')], ret='u32'),
        op('node_release', [handle('node')]),
        # x, y, rotation, scaleX, scaleY.
        op('node_transform', [handle('node'),
                              mutbuf('float', 'out', 'outCount')]),
        # field is ArtboardWire's node field; vector fields use v0, v1.
        op('node_set', [handle('node'), u32('field'), f32('v0'), f32('v1')]),
        op('node_world_transform', [handle('node'),
                                    mutbuf('float', 'out', 'outCount')]),
        op('node_set_world_transform', [
            handle('node'),
            buf('float', 'values', 'floatCount'),
        ]),
        # node:decompose(mat): the world matrix crosses, the parent-space
        # decomposition applies host side.
        op('node_decompose', [handle('node'),
                              buf('float', 'values', 'floatCount')]),
        # Retrying copy-out; ~0u means the node is not a Path.
        op('node_path_verbs', [handle('node'),
                               mutbuf('uint8_t', 'out', 'outCount')],
           ret='u32'),
        op('node_path_points', [handle('node'),
                                mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        # style, join, cap, blendMode, color, thicknessBits, featherBits;
        # returns 0 when the node carries no shape paint.
        op('node_paint', [handle('node'),
                          mutbuf('uint32_t', 'out', 'outCount')], ret='u32'),
        # Retrying copy-out of the node's transform children as new node
        # handles; handles mint only when they all fit.
        op('node_children', [handle('node'),
                             mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32'),
        # The parent as a new node handle, 0 when it is not a transform.
        op('node_parent', [handle('node')], ret='u32'),
        # The key custom properties are read by, ~0u when no property in the
        # file carries that name. Resolve once, it scans the name table.
        op('property_key', [handle('artboard'), string('name', 'length')],
           ret='u32'),
        # draw with a visitor: the host calls the module's host_draw_visit
        # export for each drawable that has custom properties. The drawable
        # handle is borrowed and goes stale when the export returns.
        op('draw_visit', [handle('artboard'), handle('renderer')]),
        # The host sets the color modulation per tagged drawable from its
        # property of this key, with no callback into the module.
        op('draw_modulated', [handle('artboard'), handle('renderer'),
                              u32('key')]),
        op('drawable_draw', [handle('drawable'), handle('renderer')]),
        # Returns the CustomPropertyKind plus one, 0 when absent; out[0]
        # receives the value bits of a number, boolean or color.
        op('drawable_value', [handle('drawable'), u32('key'),
                              mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32'),
        # Retrying copy-out; ~0u means no string property by that key.
        op('drawable_string', [handle('drawable'), u32('key'),
                               mutbuf('char', 'out', 'outCount')],
           ret='u32'),
        # Retrying copy-out of one kind byte, the name and a NUL per
        # property.
        op('drawable_properties', [handle('drawable'),
                                   mutbuf('char', 'out', 'outCount')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # The node a NodeRef input names in the calling script's artboard, 0
        # when id is 0 or names nothing, or the node is no transform of
        # type_key. Kept, like an owned node, but it reads empty once the
        # object is gone, and takes writes only during the object's advance.
        op('node_ref', [handle('object'), u32('id'), u32('type_key')],
           ret='u32'),
        # 1 while a node from node_ref still names its target: its object
        # lives, and in the editor its target is still one the input takes.
        op('node_live', [handle('node')], ret='u32'),
        # The artboard a scripted object lives in, and the object itself, as
        # node handles the module owns; 0 when the object has no artboard or
        # is not a transform. They, and the nodes reached from them, go stale
        # with the object.
        op('host_artboard', [handle('object')], ret='u32'),
        op('host_node', [handle('object')], ret='u32'),
        # Retrying copy-out of the node's name, empty when it was not
        # exported or the node is stale.
        op('node_name', [handle('node'),
                         mutbuf('char', 'out', 'outCount', written='size')],
           ret='u32'),
        # The transform of that name in the node's artboard as a new node
        # handle, 0 when there is none.
        op('node_find', [handle('node'), string('name', 'length')],
           ret='u32'),
        # width, height, minX, minY, maxX, maxY of the node's artboard.
        op('node_artboard_metrics', [handle('node'),
                                     mutbuf('float', 'out', 'outCount')]),
        # minX, minY, maxX, maxY of the node's own box (localBounds), mapped
        # through its world transform when world is 1; a zero box at the
        # origin for a node with no size of its own, or a stale one.
        op('node_bounds', [handle('node'), u32('world'),
                           mutbuf('float', 'out', 'outCount')]),
        # The key custom properties called name are read by in the calling
        # script's file, as property_key is in an artboard's.
        op('context_property_key', [handle('object'),
                                    string('name', 'length')], ret='u32'),
        # The script instance the node's scripted object runs in this module,
        # as the module's ref, 0 when it runs none here.
        op('node_script', [handle('node')], ret='u32'),
        # The node's own custom properties, as drawable_value and
        # drawable_string read a drawable's.
        op('node_value', [handle('node'), u32('key'),
                          mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32'),
        op('node_string', [handle('node'), u32('key'),
                           mutbuf('char', 'out', 'outCount')],
           ret='u32'),
        # How many fills and strokes a shape has, in draw order, writing the
        # node_paint snapshot of the one at index when there is one.
        op('node_shape_paint', [handle('node'), u32('index'),
                                mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32'),
    ]),
    # The Luau Audio surface: sources resolve from the object's file by
    # asset name, sounds come back from the play ops. Frame clocks cross as
    # f64 since the engine's run past u32; fades are frames, as the Luau
    # lane passes them.
    ns('rive_audio_v1', 'audio', [
        op('source', [handle('object'), string('name', 'nameLength')],
           ret='u32'),
        op('source_release', [handle('source')]),
        op('source_duration', [handle('source')], ret='f32'),
        op('source_sample_rate', [handle('source')], ret='u32'),
        op('source_channels', [handle('source')], ret='u32'),
        # Decodes on a job into a new shared blob of interleaved f32 frames,
        # 0 keeping the source's rate or channels: a token host_lane_wake
        # settles with the blob id, a Create code, or -1; 0 without audio.
        op('source_to_blob', [handle('source'), u32('sampleRate'),
                              u32('channels')], ret='u32'),
        # A stream that keeps a new ring topped up with records of a 16 byte
        # header and up to chunkFrames interleaved f32 frames, holding about
        # bufferFrames. A token, settled with the stream's handle once its
        # first records are queued; 0 without audio processors or when the
        # source does not decode.
        op('stream', [handle('source'), u32('sampleRate'), u32('channels'),
                      u32('chunkFrames'), u32('bufferFrames')], ret='u32'),
        # The stream's ring and seek signal, each with a hold of the caller's
        # own.
        op('stream_ring', [handle('stream')], ret='u32'),
        op('stream_seeks', [handle('stream')], ret='u32'),
        op('stream_channels', [handle('stream')], ret='u32'),
        op('stream_sample_rate', [handle('stream')], ret='u32'),
        # Drops the queued records and decodes on from frame; 1 on success.
        op('stream_seek_frame', [handle('stream'), f64('frame')], ret='u32'),
        op('stream_set_loop', [handle('stream'), u32('loop')]),
        # 1 once the source ran out and every record was written.
        op('stream_ended', [handle('stream')], ret='u32'),
        op('stream_release', [handle('stream')]),
        # Each returns a new sound handle, 0 without an engine or source.
        op('play', [handle('source')], ret='u32'),
        op('play_at_time', [handle('source'), f32('seconds')], ret='u32'),
        op('play_in_time', [handle('source'), f32('seconds')], ret='u32'),
        op('play_at_frame', [handle('source'), f64('frame')], ret='u32'),
        op('play_in_frame', [handle('source'), f64('frame')], ret='u32'),
        op('time', ret='f32'),
        op('time_frame', ret='f64'),
        op('sample_rate', ret='u32'),
        # The rate and channels a processor started now renders in, 0 when
        # none would play.
        op('processor_sample_rate', ret='u32'),
        op('processor_channels', ret='u32'),
        op('sound_release', [handle('sound')]),
        op('sound_play', [handle('sound')]),
        op('sound_pause', [handle('sound')]),
        op('sound_resume', [handle('sound')]),
        op('sound_stop', [handle('sound'), u32('fadeFrames')]),
        op('sound_seek', [handle('sound'), f32('seconds')], ret='u32'),
        op('sound_seek_frame', [handle('sound'), f64('frame')], ret='u32'),
        op('sound_completed', [handle('sound')], ret='u32'),
        op('sound_time', [handle('sound')], ret='f32'),
        op('sound_time_frame', [handle('sound')], ret='f64'),
        op('sound_volume', [handle('sound')], ret='f32'),
        op('sound_set_volume', [handle('sound'), f32('value')]),
    ]),
    ns('rive_path_v1', 'path', [
        op('new', ret='u32'),
        op('update', [
            handle('path'),
            buf('uint8_t', 'verbs', 'verbCount'),
            buf('float', 'points', 'floatCount'),
            # Ignored since paths fill clockwise, kept so baked modules link.
            u32('fillRule'),
        ]),
        op('release', [handle('path')]),
        # Appends other's host geometry through the affine values, so a path
        # built from many paths never copies points inside the module.
        op('add', [handle('path'), handle('other'), f32('xx'), f32('xy'),
                   f32('yx'), f32('yy'), f32('tx'), f32('ty')]),
        # Host composed geometry read back, size then fill.
        op('verbs', [handle('path'), mutbuf('uint8_t', 'out', 'outCount')],
           ret='u32'),
        op('points', [handle('path'), mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        # The geometry the script's effect update produced, appended into the
        # RawPath the pending callPathEffectUpdate points at; the inverse of
        # update's module-to-host crossing.
        op('effect_result', [
            buf('uint8_t', 'verbs', 'verbCount'),
            buf('float', 'points', 'floatCount'),
        ]),
    ]),
    # Path measurement over module geometry: a whole path measure or a
    # contour iterator, both copying the geometry so the module's path can
    # change underneath. Contour handles come from contour_next and answer
    # the same ops as a path measure.
    ns('rive_measure_v1', 'measure', [
        op('path_new', [
            buf('uint8_t', 'verbs', 'verbCount'),
            buf('float', 'points', 'floatCount'),
        ], ret='u32'),
        op('contours_new', [
            buf('uint8_t', 'verbs', 'verbCount'),
            buf('float', 'points', 'floatCount'),
        ], ret='u32'),
        # The next contour of an iterator handle, 0 past the last.
        op('contour_next', [handle('measure')], ret='u32'),
        op('length', [handle('measure')], ret='f32'),
        op('is_closed', [handle('measure')], ret='u32'),
        # pos.x, pos.y, tan.x, tan.y
        op('pos_tan', [handle('measure'), f32('distance'),
                       mutbuf('float', 'out', 'outCount')]),
        op('warp', [handle('measure'), f32('x'), f32('y'),
                    mutbuf('float', 'out', 'outCount')]),
        # Computes the segment host side and returns its verb count;
        # extract_read copies it out (at most three points per verb).
        op('extract', [handle('measure'), f32('startDistance'),
                       f32('endDistance'), u32('startWithMove')], ret='u32'),
        op('extract_read', [
            handle('measure'),
            mutbuf('uint8_t', 'verbs', 'verbCount'),
            mutbuf('float', 'points', 'floatCount'),
        ], ret='u32'),
        op('release', [handle('measure')]),
    ]),
    ns('rive_paint_v1', 'paint', [
        op('new', ret='u32'),
        op('release', [handle('paint')]),
        op('style', [handle('paint'), u32('value')]),
        op('color', [handle('paint'), u32('value')]),
        op('thickness', [handle('paint'), f32('value')]),
        op('join', [handle('paint'), u32('value')]),
        op('cap', [handle('paint'), u32('value')]),
        op('blend_mode', [handle('paint'), u32('value')]),
        op('feather', [handle('paint'), f32('value')]),
        op('shader', [handle('paint'), handle('shader')]),
        op('shader_transform', [
            handle('paint'),
            buf('float', 'values', 'floatCount'),
        ]),
    ]),
    # 2D canvas: an offscreen Rive render target the script draws into with
    # a frame's Renderer and composites with the image it mints. A zero size
    # allocates nothing until resize, and a size requested before the device
    # binds waits for it. Frames record through the deferred canvas host, so
    # begin_frame answers 0 without one.
    ns('rive_canvas_v1', 'canvas', [
        op('new', [u32('width'), u32('height')], ret='u32'),
        op('release', [handle('canvas')]),
        op('width', [handle('canvas')], ret='u32'),
        op('height', [handle('canvas')], ret='u32'),
        # 1 on success; a zero dimension drops the backing.
        op('resize', [handle('canvas'), u32('width'), u32('height')],
           ret='u32'),
        # Mints an image handle over the canvas's presentable RenderImage.
        op('image', [handle('canvas')], ret='u32'),
        # Mints the frame's renderer handle; clearColor is ARGB. end_frame
        # releases it, so a stashed wrapper goes stale.
        op('begin_frame', [handle('canvas'), u32('clearColor')], ret='u32'),
        op('end_frame', [handle('canvas')]),
    ]),
    # GPU tracer subset: one canvas, one clear pass. The full surface lands
    # with descriptor PODs from ore_resource_commands.hpp.
    ns('rive_gpu_v1', 'gpu', [
        # Host GPU capability snapshot in context:features() declaration
        # order, bools as 0/1, compute's from slot 21. Returns values written,
        # which is fewer than asked on an older host; 0 means no ore
        # context so the module answers conservative defaults, ~0u means
        # the recording carries no ReplayCaps yet so the module raises
        # like the Luau backend.
        op('features', [mutbuf('uint32_t', 'out', 'outCount')], ret='u32'),
        op('canvas_new', [u32('width'), u32('height')], ret='u32'),
        op('canvas_release', [handle('canvas')]),
        # Mints a view handle over the canvas's own color view; props receives
        # width, height, format, sampleCount so module-side attachment
        # validation sees real metadata.
        op('canvas_color_view', [
            handle('canvas'),
            mutbuf('uint32_t', 'props', 'propCount'),
        ], ret='u32'),
        # Mints an image handle over the canvas's presentable RenderImage,
        # the canvas .image surface.
        op('canvas_image', [handle('canvas')], ret='u32'),
        # Recreates the host canvas at a new size and mints a view over the
        # fresh color texture; props mirror canvas_color_view. The canvas
        # handle itself stays valid.
        op('canvas_resize', [
            handle('canvas'),
            u32('width'),
            u32('height'),
            mutbuf('uint32_t', 'props', 'propCount'),
        ], ret='u32'),
        # A view over the host render target, which renders under Rive's
        # content; props mirror canvas_color_view. Returns current while it
        # still names the target, 0 when the host exposes none.
        op('target_view', [
            u32('current'),
            mutbuf('uint32_t', 'props', 'propCount'),
        ], ret='u32'),
        # The blob is colorCount color attachments, then labelSize bytes of
        # label.
        op('pass_begin', [
            podref('gpu_pass_desc', 'desc'),
            buf('uint8_t', 'blob', 'blobCount'),
        ], ret='u32'),
        op('pass_set_pipeline', [handle('pass'), handle('pipeline')]),
        op('pass_set_vertex_buffer', [
            handle('pass'),
            u32('slot'),
            handle('buffer'),
            u32('offset'),
        ]),
        op('pass_set_index_buffer', [
            handle('pass'),
            handle('buffer'),
            u32('indexFormat'),
            u32('offset'),
        ]),
        op('pass_set_bind_group', [
            handle('pass'),
            u32('groupIndex'),
            handle('bindGroup'),
            buf('uint32_t', 'dynamicOffsets', 'dynamicOffsetByteCount'),
        ]),
        op('pass_set_viewport', [
            handle('pass'),
            f32('x'),
            f32('y'),
            f32('width'),
            f32('height'),
            f32('minDepth'),
            f32('maxDepth'),
        ]),
        op('pass_set_scissor', [
            handle('pass'),
            u32('x'),
            u32('y'),
            u32('width'),
            u32('height'),
        ]),
        op('pass_set_stencil_reference', [handle('pass'), u32('ref')]),
        op('pass_set_blend_color', [
            handle('pass'),
            f32('r'),
            f32('g'),
            f32('b'),
            f32('a'),
        ]),
        op('pass_draw', [
            handle('pass'),
            u32('vertexCount'),
            u32('instanceCount'),
            u32('firstVertex'),
            u32('firstInstance'),
        ]),
        op('pass_draw_indexed', [
            handle('pass'),
            u32('indexCount'),
            u32('instanceCount'),
            u32('firstIndex'),
            i32('baseVertex'),
            u32('firstInstance'),
        ]),
        op('pass_finish', [handle('pass')]),
        op('pass_release', [handle('pass')]),
        # Recording-side Image:view(): the host records the wrap by resource
        # id and the module gets a sampling view handle.
        op('image_view', [
            handle('image'),
            u32('width'),
            u32('height'),
        ], ret='u32'),
        # ore BufferDesc fields; usage is the BufferUsage enum in its low
        # byte and, above it, one bit per further usage of the buffer.
        # dataCount 0 means no initial contents.
        op('buffer_new', [
            u32('usage'),
            u32('sizeInBytes'),
            u32('immutable'),
            buf('uint8_t', 'data', 'dataCount'),
        ], ret='u32'),
        op('buffer_update', [
            handle('buffer'),
            u32('dstOffset'),
            buf('uint8_t', 'data', 'dataCount'),
        ]),
        # Copies from a shared blob of the caller's file, so the bytes
        # never pass through the module's memory.
        op('buffer_update_blob', [
            handle('buffer'),
            u32('dstOffset'),
            u32('blob'),
            u32('srcOffset'),
            u32('byteCount'),
        ]),
        # A buffer made of a range of a shared blob of the caller's file.
        op('buffer_new_blob', [
            u32('usage'),
            u32('immutable'),
            u32('blob'),
            u32('srcOffset'),
            u32('byteCount'),
        ], ret='u32'),
        op('buffer_release', [handle('buffer')]),
        op('texture_new', [podref('gpu_texture_desc', 'desc')], ret='u32'),
        op('texture_upload', [
            handle('texture'),
            podref('gpu_texture_upload', 'region'),
            buf('uint8_t', 'data', 'dataCount'),
        ]),
        op('texture_release', [handle('texture')]),
        op('sampler_new', [podref('gpu_sampler_desc', 'desc')], ret='u32'),
        op('sampler_release', [handle('sampler')]),
        op('texture_view_new', [
            handle('texture'),
            podref('gpu_texture_view_desc', 'desc'),
        ], ret='u32'),
        op('texture_view_release', [handle('view')]),
        # Which RSTB variant the replay backend consumes; the module mirrors
        # it so entry selection matches the host.
        op('shader_target', ret='u32'),
        # Copies the named ShaderAsset's RSTB container, which modules read
        # only for its entry table; returns the full length for the retrying
        # copy-out convention, 0 when absent, all ones for one with no bytes
        # at a name the std scoped, asked with no room.
        op('shader_asset_bytes', [
            handle('object'),
            string('name', 'nameLength'),
            mutbuf('uint8_t', 'out', 'outCount'),
        ], ret='u32'),
        # The asset's core id; re-decoded module-side assets lose it.
        op('shader_asset_id', [
            handle('object'),
            string('name', 'nameLength'),
        ], ret='u32'),
        # How many times the host replaced the named ShaderAsset's bytes
        # since the file loaded, plus one; 0 when there is no such asset. An
        # editor keeps a shader live from its source this way, and a script
        # that built modules from it builds them again when the number
        # moves.
        op('shader_asset_version', [
            handle('object'),
            string('name', 'nameLength'),
        ], ret='u32'),
        # The host builds the module from the named ShaderAsset, so no
        # module bytes reach a shader compiler. entry indexes the asset's
        # entry container; a whole module target's module serves them all.
        op('shader_module_from_asset', [
            handle('object'),
            string('name', 'nameLength'),
            u32('entry'),
        ], ret='u32'),
        # The same from RSTB bytes the script supplies, which skip the shader
        # signature check, so only edit time hosts link it.
        op('shader_module_from_rstb', [
            buf('uint8_t', 'rstb', 'rstbCount'),
            u32('assetId'),
            u32('entry'),
        ], ret='u32', guard='WITH_RIVE_TOOLS'),
        op('shader_module_release', [handle('shaderModule')]),
        op('bind_group_layout_new', [
            u32('groupIndex'),
            buf('rive_gpu_bind_group_layout_entry_v1', 'entries',
                'entryByteCount'),
        ], ret='u32'),
        op('bind_group_layout_release', [handle('layout')]),
        # Host derives the group's entries from the shader's binding map;
        # dynamicUBOs lists @binding values whose UBOs take dynamic offsets.
        op('bind_group_layout_from_shader', [
            handle('shaderModule'),
            u32('groupIndex'),
            buf('uint32_t', 'dynamicUBOs', 'dynamicUBOCount'),
        ], ret='u32'),
        # The same over a pipeline whose stages live in two modules, so the
        # group covers what either stage binds.
        op('bind_group_layout_from_shaders', [
            handle('vertexModule'),
            handle('fragmentModule'),
            u32('groupIndex'),
            buf('uint32_t', 'dynamicUBOs', 'dynamicUBOCount'),
        ], ret='u32'),
        # A group's layout narrowed to what a pipeline's entry points bind, as
        # WebGPU's layout 'auto' derives it; 0 when they bind nothing there.
        op('bind_group_layout_from_entries', [
            handle('vertexModule'),
            string('vertexEntry', 'vertexEntryLength'),
            handle('fragmentModule'),
            string('fragmentEntry', 'fragmentEntryLength'),
            u32('groupIndex'),
        ], ret='u32'),
        op('bind_group_new', [
            handle('layout'),
            buf('rive_gpu_bind_group_ubo_v1', 'ubos', 'uboByteCount'),
            buf('rive_gpu_bind_group_texture_v1', 'textures',
                'textureByteCount'),
            buf('rive_gpu_bind_group_sampler_v1', 'samplers',
                'samplerByteCount'),
        ], ret='u32'),
        op('bind_group_release', [handle('bindGroup')]),
        op('pipeline_new', [
            podref('gpu_pipeline_desc', 'desc'),
            buf('uint8_t', 'blob', 'blobCount'),
        ], ret='u32'),
        op('pipeline_release', [handle('pipeline')]),
        # A compute entry point's layout for one group, as
        # bind_group_layout_from_entries derives a draw's.
        op('bind_group_layout_from_compute_entry', [
            handle('shaderModule'),
            string('entry', 'entryLength'),
            u32('groupIndex'),
        ], ret='u32'),
        # bind_group_new with storage buffers, which it has no argument left
        # for.
        op('bind_group_new_v2', [
            podref('gpu_bind_group_desc', 'desc'),
            buf('uint8_t', 'blob', 'blobCount'),
        ], ret='u32'),
        # layouts holds one bind group layout handle per group, 0 for none.
        # The handle is a pipeline's, released by pipeline_release.
        op('compute_pipeline_new', [
            handle('shaderModule'),
            string('entry', 'entryLength'),
            buf('uint32_t', 'layouts', 'layoutCount'),
            string('label', 'labelLength'),
        ], ret='u32'),
        # The handle is a pass's: pass_set_bind_group, pass_finish and
        # pass_release take it.
        op('compute_pass_begin', [string('label', 'labelLength')], ret='u32'),
        op('compute_pass_set_pipeline', [handle('pass'), handle('pipeline')]),
        op('compute_pass_dispatch', [
            handle('pass'),
            u32('x'),
            u32('y'),
            u32('z'),
        ]),
        # A draw whose arguments the GPU reads from the buffer at offset:
        # draw's four, or drawIndexed's five when indexed is not 0.
        op('pass_draw_indirect', [
            handle('pass'),
            handle('buffer'),
            u32('offset'),
            u32('indexed'),
        ]),
        # A dispatch whose three counts the GPU reads from the buffer at
        # offset.
        op('compute_pass_dispatch_indirect', [
            handle('pass'),
            handle('buffer'),
            u32('offset'),
        ]),
        # A box of texels copied as they are between two texture levels,
        # between passes.
        op('texture_copy', [
            handle('source'),
            handle('destination'),
            podref('gpu_texture_copy', 'region'),
        ]),
        # A box of texels copied as they are from a texture level into a
        # readback buffer, between passes.
        op('texture_copy_to_buffer', [
            handle('source'),
            handle('destination'),
            podref('gpu_texture_buffer_copy', 'region'),
        ]),
        # Bytes copied from one buffer to another, between passes.
        op('buffer_copy', [
            handle('source'),
            u32('sourceOffset'),
            handle('destination'),
            u32('destinationOffset'),
            u32('size'),
        ]),
        # A readback buffer's bytes as a blob: a token host_lane_wake settles
        # with the blob id, a Create code, -1 when the device did not read,
        # or -2 when it was lost.
        op('buffer_read', [handle('buffer'), u32('offset'), u32('size')],
           ret='u32'),
        # context.gpuLost(): a token host_lane_wake settles with the
        # DeviceLostReason once the device is lost, and never before.
        op('lost', ret='u32'),
        # Why, for a person, with the retrying length contract. Empty
        # outside a build with tools.
        op('lost_message', [mutbuf('char', 'buffer', 'capacity')], ret='u32'),
    ]),
    # Column major 4x4 products the interpreter lanes would otherwise run
    # op by op; out may alias an input.
    ns('rive_mat4_v1', 'mat4', [
        # 64 byte column-major matrices as byte buffers, so WAMR bounds
        # checks all of each, even while the module is starting.
        op('multiply', [mutbuf('uint8_t', 'out', 'outBytes'),
                        buf('uint8_t', 'a', 'aBytes'),
                        buf('uint8_t', 'b', 'bBytes')]),
        op('invert', [mutbuf('uint8_t', 'out', 'outBytes'),
                      buf('uint8_t', 'src', 'srcBytes')],
           ret='u32'),
    ]),
    ns('rive_buffer_v1', 'buffer', [
        # type and flags are the RenderBufferType/RenderBufferFlags enums. An
        # index buffer takes one update whatever its flags.
        op('new', [u32('bufferType'), u32('flags'), u32('sizeInBytes')],
           ret='u32'),
        op('update', [handle('buffer'),
                      buf('uint8_t', 'bytes', 'byteCount')]),
        op('release', [handle('buffer')]),
    ]),
    # Instances of one mesh, drawn in a single call. Unlike a buffer these
    # are meant to be rewritten every frame, so the handle outlives an update
    # and the host resizes in place.
    ns('rive_mesh_instances_v1', 'mesh_instances', [
        op('new', [u32('count')], ret='u32'),
        op('resize', [handle('mesh_instances', 'instances'), u32('count')]),
        op('update', [
            handle('mesh_instances', 'instances'),
            u32('first'),
            buf('uint8_t', 'bytes', 'byteCount'),
        ]),
        op('release', [handle('mesh_instances', 'instances')]),
    ]),
    ns('rive_blob_v1', 'blob', [
        # Resolves a non-empty BlobAsset by name from the object's file,
        # the context:blob surface. Returns the full byte count; callers
        # retry with a larger buffer when it exceeds capacity.
        op('asset_bytes', [
            handle('object'),
            string('name', 'nameLength'),
            mutbuf('uint8_t', 'out', 'outCount'),
        ], ret='u32'),
        # The bytes of the same asset copied from offset, as many as out
        # holds.
        op('asset_read', [
            handle('object'),
            string('name', 'nameLength'),
            u32('offset'),
            mutbuf('uint8_t', 'out', 'outByteCount', written='size'),
        ], ret='u32'),
        # How many times the host replaced the named BlobAsset's bytes
        # since the file loaded, plus one; 0 when there is no such asset.
        # An editor keeps a blob live from its source file this way, and a
        # script that caches what it read re-reads when the number moves.
        op('asset_version', [
            handle('object'),
            string('name', 'nameLength'),
        ], ret='u32'),
    ]),
    ns('rive_image_v1', 'image', [
        # Resolves an ImageAsset by name from the object's file, pinning its
        # decoded RenderImage.
        op('from_asset', [handle('object'), string('name', 'length')],
           ret='u32'),
        op('width', [handle('image')], ret='u32'),
        op('height', [handle('image')], ret='u32'),
        op('release', [handle('image')]),
        # Starts a host-side async decode of encoded image bytes for
        # context:decodeImage. Completion lands on a later advance through
        # the module's host_image_decoded / host_image_decode_failed
        # exports, keyed by the module-issued token. Returns 0 when the
        # host build carries no decoders.
        op('decode', [buf('uint8_t', 'bytes', 'byteCount'), u32('token')],
           ret='u32'),
        op('decode_cancel', [u32('token')]),
        # Decodes encoded image bytes into a new image through the host's
        # factory, on the calling thread, for context:loadImage. Returns 0
        # when the host has no factory or a native one cannot decode the
        # bytes; the web and deferred factories return an image that decodes
        # later, blank when the bytes are bad.
        op('load', [buf('uint8_t', 'bytes', 'byteCount')], ret='u32'),
        # An image from width * height premultiplied RGBA8 pixels, for
        # Image.fromPixels; 0 when the size does not match or the renderer
        # cannot make one.
        op('from_pixels', [
            u32('width'),
            u32('height'),
            buf('uint8_t', 'pixels', 'byteCount'),
        ], ret='u32'),
    ]),
    # The Luau Font builtin: metrics, variable instances and glyph outlines.
    ns('rive_font_v1', 'font', [
        op('from_asset', [handle('object'), string('name', 'length')],
           ret='u32'),
        op('decode', [buf('uint8_t', 'bytes', 'byteCount')], ret='u32', guard='WITH_RIVE_TEXT'),
        op('release', [handle('font')]),
        # ascent, descent, capHeight, xHeight for a 1 point font.
        op('metrics', [handle('font'), mutbuf('float', 'out', 'outCount')]),
        op('weight', [handle('font')], ret='u32'),
        op('is_italic', [handle('font')], ret='u32'),
        op('axis_count', [handle('font')], ret='u32'),
        # tag bits, min, default, max
        op('axis', [handle('font'), u32('index'),
                    mutbuf('float', 'out', 'outCount')]),
        op('axis_value', [handle('font'), u32('tag')], ret='f32'),
        # Feature tags; returns the count whatever the capacity.
        op('features', [handle('font'),
                        mutbuf('uint32_t', 'out', 'outCount')], ret='u32'),
        op('has_glyph', [handle('font'), u32('codepoint')], ret='u32'),
        # Axis coords and features as (tag, value bits) pairs.
        op('with_options', [handle('font'),
                            buf('uint32_t', 'coords', 'coordCount'),
                            buf('uint32_t', 'features', 'featureCount')],
           ret='u32'),
        # A glyph outline wound for a clockwise fill, size then fill.
        op('glyph_verbs', [handle('font'), u32('glyph'),
                           mutbuf('uint8_t', 'out', 'outCount')], ret='u32',
           guard='WITH_RIVE_TEXT'),
        op('glyph_points', [handle('font'), u32('glyph'),
                            mutbuf('float', 'out', 'outCount')], ret='u32',
           guard='WITH_RIVE_TEXT'),
    ]),
    # The Luau Text builtin: styled runs laid out by the runtime shaper, drawn
    # whole or read back as lines of glyphs in visual order.
    ns('rive_text_v1', 'text', [
        op('new', ret='u32', guard='WITH_RIVE_TEXT'),
        op('release', [handle('text')], guard='WITH_RIVE_TEXT'),
        # paint 0 draws nothing for the run unless draw is given a paint.
        op('append', [handle('text'), string('chars', 'length'),
                      handle('font'), handle('paint'), f32('size'),
                      f32('lineHeight'), f32('letterSpacing'),
                      u32('foreground')], guard='WITH_RIVE_TEXT'),
        # The marks the next append's run carries, then forgotten: each
        # paint 0 for none.
        op('set_marks', [handle('text'), handle('highlight'),
                         handle('underline'), handle('strikethrough')],
           guard='WITH_RIVE_TEXT'),
        op('clear', [handle('text')], guard='WITH_RIVE_TEXT'),
        op('layout', [handle('text'), podref('text_layout_desc', 'desc')], guard='WITH_RIVE_TEXT'),
        op('draw', [handle('text'), handle('renderer'), handle('paint')], guard='WITH_RIVE_TEXT'),
        # Lines first to last, zero based and inclusive, where they sit in the
        # full layout; a range past either end clamps.
        op('draw_lines', [handle('text'), handle('renderer'), u32('first'),
                          u32('last'), handle('paint')], guard='WITH_RIVE_TEXT'),
        # minX, minY, maxX, maxY
        op('bounds', [handle('text'), mutbuf('float', 'out', 'outCount')], guard='WITH_RIVE_TEXT'),
        op('length', [handle('text')], ret='u32', guard='WITH_RIVE_TEXT'),
        # Flat four byte word records, size then fill; text.as names the
        # words. Glyphs come line by line in visual order. Reading lines
        # builds no run or glyph records; the font handles runs name are
        # minted, and the ones no run uses given back, when runs or glyphs
        # are read.
        op('lines', [handle('text'), mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32', guard='WITH_RIVE_TEXT'),
        op('runs', [handle('text'), mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32', guard='WITH_RIVE_TEXT'),
        op('glyphs', [handle('text'), mutbuf('uint32_t', 'out', 'outCount')],
           ret='u32', guard='WITH_RIVE_TEXT'),
        op('hit_test', [handle('text'), f32('x'), f32('y')], ret='u32', guard='WITH_RIVE_TEXT'),
        # x, top, bottom; returns 0 when the text has no layout.
        op('caret', [handle('text'), u32('index'),
                     mutbuf('float', 'out', 'outCount')], ret='u32', guard='WITH_RIVE_TEXT'),
        # minX, minY, maxX, maxY per rect; returns the float count.
        op('selection_rects', [handle('text'), u32('from'), u32('to'),
                               mutbuf('float', 'out', 'outCount')],
           ret='u32', guard='WITH_RIVE_TEXT'),
    ]),
    ns('rive_shader_v1', 'shader', [
        op('linear', [
            f32('sx'),
            f32('sy'),
            f32('ex'),
            f32('ey'),
            addr('uint32_t', 'colors'),
            addr('float', 'stops'),
            u32('count'),
        ], ret='u32'),
        op('radial', [
            f32('cx'),
            f32('cy'),
            f32('radius'),
            addr('uint32_t', 'colors'),
            addr('float', 'stops'),
            u32('count'),
        ], ret='u32'),
        op('release', [handle('shader')]),
    ]),
    # Tests suites' blob(name): the full byte count, size then fill, 0 when
    # the blob is missing or empty; outside test runs every blob is missing.
    ns('rive_test_v1', 'test', [
        op('blob', [string('name', 'nameLength'),
                    mutbuf('uint8_t', 'out', 'outCount')], ret='u32'),
    ]),
    # The children a Transition's changed and draw receive, valid for that
    # call only.
    ns('rive_transition_v1', 'transition', [
        op('child_draw', [handle('child'), handle('renderer')]),
        op('child_width', [handle('child')], ret='f32'),
        op('child_height', [handle('child')], ret='f32'),
        # The child's artboard as a node handle the module owns, 0 when the
        # child has none. Unlike the child, it and the nodes reached from it
        # (rive_artboard_v1's node ops) last the whole transition: they go
        # stale once it completes, another starts, or the child's artboard
        # is replaced.
        op('child_artboard', [handle('child')], ret='u32'),
    ]),
    ns('rive_renderer_v1', 'renderer', [
        op('save', [handle('renderer')]),
        op('restore', [handle('renderer')]),
        op('transform', [
            handle('renderer'),
            f32('xx'),
            f32('xy'),
            f32('yx'),
            f32('yy'),
            f32('tx'),
            f32('ty'),
        ]),
        op('draw_path', [
            handle('renderer'),
            handle('path'),
            handle('paint'),
        ]),
        op('clip_path', [handle('renderer'), handle('path')]),
        op('modulate_opacity', [handle('renderer'), f32('opacity')]),
        # color is packed ARGB; replace sets it instead of multiplying.
        op('modulate_color', [handle('renderer'), u32('color'),
                              u32('replace')]),
        # sampler is ImageSampler::asKey(); blend is the BlendMode enum.
        op('draw_image', [
            handle('renderer'),
            handle('image'),
            u32('sampler'),
            u32('blend'),
            f32('opacity'),
        ]),
        # Counts derive from the buffer sizes host side; more than seven
        # integer args would spill to the stack, which WAMR's generic native
        # invocation drops.
        op('draw_image_mesh', [
            handle('renderer'),
            handle('image'),
            u32('sampler'),
            handle('vertexBuffer'),
            handle('uvBuffer'),
            handle('indexBuffer'),
            u32('blend'),
            f32('opacity'),
        ]),
        # Blend is always srcOver and opacity is per instance, which is what
        # buys the room to pass the instances; this sits exactly on the seven
        # integer ceiling, so the data cannot also cross inline as a buf.
        op('draw_image_mesh_instanced', [
            handle('renderer'),
            handle('image'),
            u32('sampler'),
            handle('vertexBuffer'),
            handle('uvBuffer'),
            handle('indexBuffer'),
            handle('instances'),
        ]),
    ]),
    # fetch(): the host runs NetPolicy, the limits and the transport. The
    # request is a NetWire stream; the outcome lands on a later advance
    # through the module's host_fetch_resolved / host_fetch_failed exports,
    # keyed by the module-issued token. fetch returns 0 when the host was
    # built without fetch() support and nothing will ever settle, or when
    # the token is already in flight.
    ns('rive_net_v1', 'net', [
        op('fetch', [buf('uint8_t', 'request', 'requestCount'),
                     u32('token')], ret='u32'),
        op('fetch_cancel', [u32('token')]),
        # A response body that streams, named by its fetch's token from the
        # response on. body_read answers the bytes waiting for body_take, 0
        # when none have arrived or the read failed (host_fetch_body says
        # which, later), or NetWire::kBodyEnd.
        op('body_read', [u32('token')], ret='u32'),
        op('body_take', [u32('token'),
                         mutbuf('uint8_t', 'out', 'outByteCount',
                                written='size')], ret='u32'),
        # The whole body gathered into a shared blob, so it never enters
        # module memory: its id, or 0 when host_fetch_body brings it later.
        op('body_blob', [u32('token')], ret='u32'),
        # The read or the whole body the module waited for was cancelled:
        # nothing is owed through host_fetch_body, and the body keeps what
        # has arrived for whoever asks next.
        op('body_unwait', [u32('token')]),
        op('body_cancel', [u32('token')]),
    ]),
    # std/rive/socket.as: a WebSocket the module polls, for rive/cloud's
    # rooms. open answers a socket, or 0 when the host has none or may not
    # open the address; state and close_code are socket.as's. next_length is
    # 0xFFFFFFFF without a message to take, and take needs a buffer it fits.
    ns('rive_socket_v1', 'socket', [
        op('open', [string('url', 'urlLength')], ret='u32'),
        op('state', [u32('socket')], ret='u32'),
        op('close_code', [u32('socket')], ret='u32'),
        op('buffered', [u32('socket')], ret='u32'),
        op('send', [u32('socket'), buf('uint8_t', 'bytes', 'byteCount')]),
        op('next_length', [u32('socket')], ret='u32'),
        op('take', [u32('socket'),
                    mutbuf('uint8_t', 'out', 'outByteCount',
                           written='size')], ret='u32'),
        # Closes and forgets it.
        op('close', [u32('socket'), u32('code')]),
        # Whether the host keeps the module advancing with no socket too.
        op('hold', [u32('on')]),
    ]),
    # std/rive/datagram.as: unreliable datagrams the module polls, for
    # rive/cloud's rooms beside their socket. has says whether the host can
    # open a transport ("netcode", "webrtc"); open answers a datagram, or 0
    # when it cannot or the VM holds no Cloud socket. setup is the
    # transport's start (a netcode connect token); signal and take_signal
    # carry what a transport trades on the way up (WebRTC's offer and
    # answer). state is datagram.as's; close_code why it closed.
    # next_length and next_signal_length are 0xFFFFFFFF with nothing to take.
    ns('rive_datagram_v1', 'datagram', [
        op('has', [string('transport', 'transportLength')], ret='u32'),
        op('open', [string('transport', 'transportLength'),
                    buf('uint8_t', 'setup', 'setupCount')], ret='u32'),
        op('state', [u32('datagram')], ret='u32'),
        op('close_code', [u32('datagram')], ret='u32'),
        op('send', [u32('datagram'), buf('uint8_t', 'bytes', 'byteCount')]),
        op('next_length', [u32('datagram')], ret='u32'),
        op('take', [u32('datagram'),
                    mutbuf('uint8_t', 'out', 'outByteCount',
                           written='size')], ret='u32'),
        op('signal', [u32('datagram'),
                      buf('uint8_t', 'bytes', 'byteCount')]),
        op('next_signal_length', [u32('datagram')], ret='u32'),
        op('take_signal', [u32('datagram'),
                           mutbuf('uint8_t', 'out', 'outByteCount',
                                  written='size')], ret='u32'),
        # Closes and forgets it.
        op('close', [u32('datagram')]),
    ]),
    # context:decodeFile and what it returns: decoded files and their
    # bindable artboards are host objects behind handles. The bindable ops
    # and host_bindable need no networking; decode answers unavailable
    # without it.
    ns('rive_file_v1', 'file', [
        # 0 when no file results, with statusOut[0] set to the
        # FileDecodeWire status saying why.
        op('decode', [buf('uint8_t', 'bytes', 'byteCount'),
                      mutbuf('uint32_t', 'statusOut', 'statusCount')],
           ret='u32'),
        # decode from a shared blob of the caller's file, so the bytes never
        # enter module memory.
        op('decode_blob', [u32('blob'),
                           mutbuf('uint32_t', 'statusOut', 'statusCount')],
           ret='u32'),
        op('release', [handle('file')]),
        # The artboard count, then each name by index with the retrying
        # length contract; names are file data and may hold any character.
        op('artboard_count', [handle('file')], ret='u32'),
        op('artboard_name', [handle('file'), u32('index'),
                             mutbuf('char', 'buffer', 'capacity')],
           ret='u32'),
        # The named artboard, or the file's default one when useDefault is
        # set, with an instance of its own view model; 0 when absent.
        op('bindable', [handle('file'), string('name', 'nameLength'),
                        u32('useDefault')], ret='u32'),
        op('bindable_release', [handle('bindable')]),
        op('bindable_name', [handle('bindable'),
                             mutbuf('char', 'buffer', 'capacity')],
           ret='u32'),
        # The instance of the artboard's own view model as a rive_data_v1
        # vmi handle; 0 when the artboard has none.
        op('bindable_data', [handle('bindable')], ret='u32'),
        # One of the script's own file's artboards (context.bindableArtboard),
        # by name or the default artboard when useDefault is set, pinned to
        # no file and with no view model of its own, so a host binds it as
        # it binds an authored artboard id; 0 when absent.
        op('host_bindable', [handle('object'), string('name', 'nameLength'),
                             u32('useDefault')], ret='u32'),
        # Both handles carry the same bindable artboard.
        op('bindable_equal', [handle('a'), handle('b')], ret='u32'),
        # The bindable artboard's stable id, to hash it by; 0 for a stale
        # handle.
        op('bindable_identity', [handle('bindable')], ret='u32'),
        # A new instance of the named artboard, or of the file's default one
        # when useDefault is set, as a rive_artboard_v1 handle the module
        # owns: a root bound to its own view model instance and its file's
        # global view model instances; 0 when absent.
        op('artboard', [handle('file'), string('name', 'nameLength'),
                        u32('useDefault')], ret='u32'),
        # decode onto a lane of the file's own (ArtboardLane): mode is
        # IsolationWire's threaded or process, and stopAfterMs how long the
        # lane may stay busy before it is stopped, 0 for never. The file
        # loads there, so its handle answers nothing until its loaded token
        # settles. A host with no such lane to give decodes as decode does
        # and warns.
        op('decode_apart', [buf('uint8_t', 'bytes', 'byteCount'),
                            u32('mode'), f64('stopAfterMs'),
                            mutbuf('uint32_t', 'statusOut', 'statusCount')],
           ret='u32'),
        op('decode_blob_apart', [u32('blob'), u32('mode'),
                                 f64('stopAfterMs'),
                                 mutbuf('uint32_t', 'statusOut',
                                        'statusCount')],
           ret='u32'),
        # A main lane await that settles once the file has loaded on its
        # lane, with a FileDecodeWire status; 0 for a file with nothing to
        # wait for.
        op('loaded', [handle('file')], ret='u32'),
        # IsolationWire: where the file lives.
        op('isolation', [handle('file')], ret='u32'),
        # Lets the file's scripts see the headset the caller sees. Without
        # it a decoded file is told there is none.
        op('grant_xr', [handle('file')]),
        # A handle on the lane the file's artboards run on, the main lane
        # for a file decoded by decode. rive_lanes_v1 reads its state, stops
        # it and releases the handle; the lane itself lasts as long as the
        # file or one of its artboards is held.
        op('lane', [handle('file')], ret='u32'),
        op('lane_isolation', [handle('lane')], ret='u32'),
        # Whether stopping it can end a script call it is inside.
        op('lane_stoppable', [handle('lane')], ret='u32'),
        # Milliseconds the lane has been inside the frame it is on, 0
        # between frames.
        op('lane_busy_ms', [handle('lane')], ret='f64'),
        # How many of the lane's frames the host has taken, 0 for the main
        # lane.
        op('lane_frames', [handle('lane')], ret='f64'),
        op('lane_stop_after_ms', [handle('lane')], ret='f64'),
        op('lane_set_stop_after_ms', [handle('lane'), f64('ms')]),
        # How long a draw of one of the lane's artboards waits for the frame
        # the last advance asked for.
        op('lane_patience_ms', [handle('lane')], ret='f64'),
        op('lane_set_patience_ms', [handle('lane'), f64('ms')]),
    ]),
    # Jobs, workers and audio processors, each an instance of its lane module;
    # kinds and states are lane_layout.py's.
    ns('rive_lanes_v1', 'lanes', [
        # 0 when there is no such section or entry, lane_layout.py's Start
        # when the section failed to load. The lane keeps what holds names
        # alive until it is gone.
        op('start', [u32('kind'), u32('entry'),
                     buf('uint8_t', 'input', 'inputByteCount'),
                     buf('uint32_t', 'holds', 'holdCount')], ret='u32'),
        op('state', [handle('lane')], ret='u32'),
        # The failure's UTF-8 on the retrying length contract, its full size
        # every time; 0 unless the lane failed.
        op('failed', [handle('lane'),
                      mutbuf('char', 'buffer', 'capacity', written='size')],
           ret='u32'),
        # A job not yet started is dropped; anything else is asked to end.
        op('stop', [handle('lane')]),
        op('release', [handle('lane')]),
        # A done job's or worker's result, written straight into module memory
        # so it crosses once; always its full size.
        op('result', [handle('lane'), addr('uint8_t', 'out', writes=True),
                      u32('outCount')],
           ret='u32'),
        # Main lane awaits, tokens a poll settles through host_lane_wake: a
        # watch with the final state, a wait with the sequence or -1.
        op('watch', [handle('lane')], ret='u32'),
        # Signal 0 waits only for the timeout.
        op('wait', [u32('signal'), f64('after'), f64('timeoutSeconds')],
           ret='u32'),
        # Drops a wait whose promise was cancelled.
        op('cancel_wait', [u32('token')]),
        # Blocks the main lane until the signal's sequence passes after: the
        # sequence, or a wait code of lane_layout.py. The wait never outlasts
        # the caller's call budget, nor the wait limit when it has none.
        op('wait_within', [u32('signal'), f64('after'),
                           f64('timeoutSeconds')], ret='f64', lanes=(),
           lane_refusal='blocks on a signal, which only the main lane may; a '
           'worker awaits Signal.next or Port.receive instead'),
    ], boots=True),
    # Jobs: pure functions run on a pool thread or on the joiner.
    ns('rive_jobs_v1', 'jobs', [
        op('threads', ret='u32'),
        # Runs an unstarted job here when the caller has no budget, else
        # waits within it; the state it ended in, or lane_layout.py's Join.
        op('join', [handle('job'), f64('timeoutSeconds')], ret='u32'),
        # Index plus one of a finished job, 0 when the timeout expired first,
        # or the JoinAny code of lane_layout.py as join refuses.
        op('join_any', [buf('uint32_t', 'jobs', 'count'),
                        f64('timeoutSeconds')], ret='u32'),
    ], boots=True),
    # Parallel calls: one function run on several threads at once over the
    # main module's own memory, and joined before the call returns.
    ns('rive_parallel_v1', 'parallel', [
        # The most parts a run would get now: the threads it may use with
        # the main lane, or 1 where it would get one.
        op('size', ret='u32'),
        # Runs the call whose control block lane_layout.py's Parallel group
        # lays out at control. With atOnce set, the call gets one part per
        # thread it runs on, and count says how many. A part that traps traps
        # the caller once every part has stopped. Answers how many threads
        # ran parts.
        op('run', [u32('control')], ret='u32', guard='RIVE_WASM_PARALLEL'),
        # Part 0 calls it where its caller cannot park, now and then while
        # it waits at a sync and each time it asks stopping(), so the host
        # can stop a call with a part that never started. Only the page's
        # runner acts on it.
        op('waiting', [u32('control')], web_js='undefined'),
    ], boots=True, as_class=False),
    # Memory every lane shares, by process wide id. Creates answer an id or a
    # shared_layout.py Create code; reads answer size plus one, 0 when empty.
    ns('rive_shared_v1', 'shared', [
        op('region_create', [u32('size')], ret='u32'),
        op('region_size', [u32('region')], ret='u32'),
        # A RegionLock code of shared_layout.py. The wait never outlasts the
        # caller's call budget, nor the wait limit when it has none.
        op('region_lock', [u32('region'), f64('timeoutSeconds')], ret='u32',
           lanes=('job', 'worker'),
           lane_refusal='locks a shared region, which the audio thread may '
           'not wait on; share through atomics, rings and snapshots instead'),
        op('region_unlock', [u32('region')]),
        # Only the lane holding the region reaches its bytes.
        op('region_read', [u32('region'), u32('offset'),
                           mutbuf('uint8_t', 'out', 'outByteCount',
                                  written='whole')],
           ret='u32'),
        op('region_write', [u32('region'), u32('offset'),
                            buf('uint8_t', 'data', 'dataByteCount')],
           ret='u32'),
        op('region_poisoned', [u32('region')], ret='u32'),
        # Each answers -1 for a word outside the region or a region gone, so
        # the std throws without asking the size first. Add and compare
        # exchange answer the value before the operation.
        op('atomic_load', [u32('region'), u32('offset')], ret='f64'),
        op('atomic_store', [u32('region'), u32('offset'), u32('value')],
           ret='f64'),
        op('atomic_add', [u32('region'), u32('offset'), u32('value')],
           ret='f64'),
        op('atomic_cas', [u32('region'), u32('offset'), u32('expected'),
                          u32('desired')], ret='f64'),
        op('ring_create', [u32('capacity')], ret='u32'),
        # A RingWrite code of shared_layout.py. The record holds what holds
        # names until read, then its reader does.
        op('ring_write', [u32('ring'), buf('uint8_t', 'data',
                                           'dataByteCount'),
                          buf('uint32_t', 'holds', 'holdCount')], ret='u32'),
        op('ring_read', [u32('ring'),
                         mutbuf('uint8_t', 'out', 'outByteCount',
                                written='size_plus_one')], ret='u32'),
        # Pops the head record when it is larger than capacity, as a reader
        # drops one too large for its buffer: its size plus one, 0 when there
        # was none to drop.
        op('ring_drop', [u32('ring'), u32('capacity')], ret='u32'),
        op('ring_used', [u32('ring')], ret='u32'),
        # The signal notified on each write (space 0) or read (space 1).
        op('ring_signal', [u32('ring'), u32('space')], ret='u32'),
        # Values up to capacity bytes; a publish never allocates.
        op('snapshot_create', [u32('capacity')], ret='u32'),
        # 1 when the value fit, 0 past the capacity. The snapshot holds what
        # its latest value names, and each read hands its reader its own holds.
        op('snapshot_publish', [u32('snapshot'),
                                buf('uint8_t', 'data', 'dataByteCount'),
                                buf('uint32_t', 'holds', 'holdCount')],
           ret='u32'),
        op('snapshot_read', [u32('snapshot'),
                             mutbuf('uint8_t', 'out', 'outByteCount',
                                    written='size_plus_one')],
           ret='u32'),
        op('snapshot_seq', [u32('snapshot')], ret='f64'),
        # The main lane has decoded what it read, each handle taking a hold
        # of its own, so the read's holds go.
        op('read_done', lanes=()),
        op('signal_create', ret='u32'),
        op('signal_notify', [u32('signal')]),
        op('signal_seq', [u32('signal')], ret='f64'),
        # Bytes fixed from creation on, so reads take no lock.
        op('blob_create', [buf('uint8_t', 'data', 'dataByteCount')],
           ret='u32'),
        op('blob_size', [u32('blob')], ret='u32'),
        # The bytes copied from offset, as many as out holds.
        op('blob_read', [u32('blob'), u32('offset'),
                         mutbuf('uint8_t', 'out', 'outByteCount',
                                written='size')], ret='u32'),
        # Another hold on an object the caller's VM made; 0 once it is gone.
        op('retain', [u32('object')], ret='u32'),
        op('release', [u32('object')]),
    ], lanes=LANES, boots=True),
    # What an editor answers a plugin about the file it edits, as the plugin
    # asks rather than with every snapshot.
    ns('rive_editor_v1', 'editor', [
        # The bytes of a buffer input (a typed array or ArrayBuffer) of the
        # scripted object the editor names by id, at its path ("mesh" or
        # "rig.bones.2.weights"), copied from offset, as many as out holds.
        # Answers the input's full byte count, 0 when there is none, so a
        # first call with no room asks the size.
        op('input_bytes', [
            string('objectId', 'objectIdLength'),
            string('path', 'pathLength'),
            u32('offset'),
            mutbuf('uint8_t', 'out', 'outByteCount', written='size'),
        ], ret='u32', guard='WITH_RIVE_TOOLS'),
    ], as_class=False),
    # Head mounted hosts. Every op answers 0 on a flat one.
    ns('rive_xr_v1', 'xr', [
        # props receives the session state, blend mode, view count, latched
        # frame id, world origin, input count, multiview and whether this
        # file may configure. Returns 0 on a flat host, props unwritten.
        op('views', [mutbuf('uint32_t', 'props', 'propCount')], ret='u32'),
        # out receives a view's position x y z, orientation x y z w, the
        # fov's left right up down, then near and far. Returns the view's
        # eye plus one, 0 past the last view.
        op('view', [u32('index'), mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        # out receives an input's aim position x y z and orientation x y z w,
        # the same for its grip, then select, squeeze and the thumbstick's x
        # and y. Returns 0 past the last input, else bit 0 set, handedness in
        # bits 1 and 2, kind in bits 3 to 5, bit 6 for an aim, bit 7 for a
        # grip, bit 8 for joints, then the thumbstick's click, the primary,
        # secondary and menu buttons in bits 9 to 12.
        op('input', [u32('index'), mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        # Shakes an input: amplitude 0 to 1, for seconds, at a frequency in
        # hertz or the host's own at 0. Ignored where the host cannot.
        op('vibrate', [u32('index'), f32('amplitude'), f32('seconds'),
                       f32('frequency')]),
        # out receives a hand's 26 joints, each as position x y z,
        # orientation x y z w, then radius. Returns 0, writing nothing, when
        # the input has no joints or out is too small.
        op('input_joints', [u32('index'), mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        # When the latched frame is expected on screen, in seconds.
        op('display_time', ret='f64'),
        # A view over the image the host hands a view, and over its depth
        # image; both mirror rive_gpu_v1.target_view.
        op('view_target', [
            u32('index'),
            u32('current'),
            mutbuf('uint32_t', 'props', 'propCount'),
        ], ret='u32'),
        op('view_depth', [
            u32('index'),
            u32('current'),
            mutbuf('uint32_t', 'props', 'propCount'),
        ], ret='u32'),
        # The clip planes the host builds its next cameras with. A pair that
        # is not two distances in order is ignored.
        op('set_clip', [f32('nearZ'), f32('farZ')]),
        op('near', ret='f32'),
        op('far', ret='f32'),
        # What the script would like the next session's blend mode and world
        # origin to be.
        op('prefer_blend_mode', [u32('mode')]),
        op('prefer_space', [u32('space')]),
        # The display's refresh rate in hertz, 0 where the host does not
        # say, the rates it can run at, and the one the script would like.
        op('refresh_rate', ret='f32'),
        op('refresh_rates', [mutbuf('float', 'out', 'outCount')], ret='u32'),
        op('prefer_refresh_rate', [f32('hertz')]),
        # How far the views' edges drop in resolution, 0 to 3: what the
        # host gives, and what the script would like.
        op('foveation', ret='u32'),
        op('prefer_foveation', [u32('level')]),
        # The real room. request_room says a script would like it; room
        # answers its state, 0 where the host has none, and writes the
        # revision of its planes and their count into props.
        op('request_room', []),
        op('request_room_setup', []),
        op('room', [mutbuf('uint32_t', 'props', 'propCount')], ret='u32'),
        # out receives a plane's position x y z, orientation x y z w, width
        # and height. Returns 0 past the last plane, else bit 0 set, its
        # alignment in bits 1 and 2, its kind in bits 3 to 5 and its id from
        # bit 8 up.
        op('plane', [u32('index'), mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        # out receives a plane's outer edge as x y pairs. Returns how many
        # points it has, writing none of them when out is too small.
        op('plane_outline', [u32('index'),
                             mutbuf('float', 'out', 'outCount')], ret='u32'),
        # ray is an origin x y z then a direction x y z. out receives the
        # hit's position, normal and distance. Returns the plane's id, 0 for
        # no hit.
        op('raycast_planes', [buf('float', 'ray', 'rayCount'),
                              mutbuf('float', 'out', 'outCount')], ret='u32'),
        # pose is a position x y z then an orientation x y z w. Returns an
        # anchor's id, 0 where the host has none to give.
        op('anchor_new', [buf('float', 'pose', 'poseCount')], ret='u32'),
        # out receives where the anchor is. Returns its state: 0 pending, 1
        # tracked, 2 lost, 3 gone.
        op('anchor', [u32('id'), mutbuf('float', 'out', 'outCount')],
           ret='u32'),
        op('anchor_release', [u32('id')]),
        # out receives the flat panel's position x y z, orientation x y z w,
        # then width and height in meters. Returns bits: 1 visible, 2 follows
        # the head, 4 placed by a script, 8 the host draws a cursor.
        op('panel', [mutbuf('float', 'out', 'outCount')], ret='u32'),
        op('panel_show', [u32('visible')]),
        op('panel_follow_head', [u32('follows')]),
        op('panel_cursor', [u32('shown')]),
        # A pose whose orientation has no length, or a size that is not
        # above zero, is ignored.
        op('panel_place', [
            f32('x'), f32('y'), f32('z'),
            f32('qx'), f32('qy'), f32('qz'), f32('qw'),
        ]),
        op('panel_resize', [f32('width'), f32('height')]),
    ], as_class=False),
    # The core objects of the file an editor has open, as a plugin reads
    # them (rive/core). An object is named by the two halves of its id, a
    # type and a property by their keys. Every op answers 0 or nothing for
    # what the file has not, and for an editor that answers none of this.
    ns('rive_core_v1', 'core', [
        # The type key of the object, 0 for none.
        op('type_of', [u32('client'), u32('object')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('type_extends', [u32('typeKey'), u32('base')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('type_name', [u32('typeKey'),
                         mutbuf('char', 'out', 'outCount', written='size')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        op('type_key', [string('name', 'nameLength')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('property_name', [u32('key'),
                             mutbuf('char', 'out', 'outCount',
                                    written='size')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        op('property_key', [u32('typeKey'), string('name', 'nameLength')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # A CoreKind, and CoreFlag bits.
        op('property_kind', [u32('key')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('property_flags', [u32('key')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        # A type's properties, inherited ones included.
        op('property_count', [u32('typeKey')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('property_at', [u32('typeKey'), u32('index')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('has', [u32('client'), u32('object'), u32('key')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        # A double, integer, bool or color property.
        op('get_number', [u32('client'), u32('object'), u32('key')],
           ret='f64', guard='WITH_RIVE_TOOLS'),
        op('get_text', [u32('client'), u32('object'), u32('key'),
                        mutbuf('char', 'out', 'outCount', written='size')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # The id an id property holds, as its two halves. Answers 0 with
        # nothing written for none.
        op('get_id', [u32('client'), u32('object'), u32('key'),
                      mutbuf('uint32_t', 'out', 'outCount', written='whole')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # The objects of typeKey, or a type derived from it, whose id
        # property `link` names the owner, in the editor's order.
        op('owned_count', [u32('client'), u32('object'), u32('link'),
                           u32('typeKey')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        op('owned_at', [u32('client'), u32('object'), u32('link'),
                        u32('typeKey'), u32('index'),
                        mutbuf('uint32_t', 'out', 'outCount',
                               written='whole')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # Every object of typeKey or a type derived from it.
        op('all_count', [u32('typeKey')], ret='u32',
           guard='WITH_RIVE_TOOLS'),
        op('all_at', [u32('typeKey'), u32('index'),
                      mutbuf('uint32_t', 'out', 'outCount', written='whole')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # What the editor computes from the objects, as it shows them. A
        # world transform is xx, xy, yx, yy, tx, ty in the object's
        # artboard; answers 0 with nothing written for an object with none.
        op('world_transform', [u32('client'), u32('object'),
                               mutbuf('float', 'out', 'outCount',
                                      written='whole')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # minX, minY, maxX, maxY in the object's own space or, with
        # `world`, its artboard's.
        op('bounds', [u32('client'), u32('object'), u32('world'),
                      mutbuf('float', 'out', 'outCount', written='whole')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
        # Draws an artboard as the file has it, its origin at the
        # renderer's. Answers 0 with nothing drawn for one the editor
        # cannot show.
        op('draw', [u32('client'), u32('object'), handle('renderer')],
           ret='u32', guard='WITH_RIVE_TOOLS'),
    ], as_class=False),
    # Host FFI extensions: capability check, overflow and settled async result
    # reads, and extension resource release.
    ns('rive_ffi_v1', 'ffi', [
        # Whether the extension, or one of its functions, is registered and
        # granted to this file.
        op('has', [string('module', 'moduleLength'),
                   string('field', 'fieldLength')], ret='u32',
           lanes=('job', 'worker')),
        # The bytes a call left for its caller: the last sync call's when
        # token is 0, else that settled token's.
        op('take', [u32('token'),
                    mutbuf('uint8_t', 'out', 'outByteCount', written='size')],
           ret='u32', lanes=('job', 'worker')),
        # Destroys an extension resource, whichever extension made it.
        op('release', [u32('handle')]),
    ], boots=True, as_class=False),
]


def lane_import(module, lanes, name=None, prefix=False, refusal=None):
    return {'module': module, 'name': name, 'lanes': lanes, 'prefix': prefix,
            'refusal': refusal}


# What lane modules may import besides the namespaces above: the natives the
# host registers by hand for lanes, FFI lane imports, and the console.
# Starting a timer allocates, so the audio thread keeps none. Server code
# reaches Rive Cloud only through rive_server_v1, which the script host
# answers.
LANE_IMPORTS = [
    lane_import('rive_lane_v1', ALL_LANES),
    lane_import('rive_job_v1', ('job',)),
    lane_import('rive_worker_v1', ('worker',)),
    lane_import('rive_server_v1', ('backend',)),
    lane_import('ffi-lane:', ('job', 'worker'), prefix=True,
                refusal='calls an FFI extension, which an audio processor '
                'cannot reach'),
] + [lane_import('env', ALL_LANES, 'console.' + level)
     for level in ('caller', 'log', 'debug', 'info', 'warn', 'error')] + [
    lane_import('env', ('job', 'worker'), 'console.' + timer)
    for timer in ('time', 'timeLog', 'timeEnd')]

# Leaf ops never call back into a module (no listeners, no nested scripts),
# so the interpreter runs them without a frame of its own. Setters, triggers
# and list edits notify listeners synchronously and must stay out.
ALL_OPS = None
LEAF_OPS = {
    'rive_data_v1': {
        'vmi_number', 'vmi_boolean', 'vmi_string', 'vmi_trigger', 'vmi_color',
        'vmi_view_model', 'vmi_list', 'vmi_enum', 'vmi_image', 'vmi_font',
        'vmi_blob', 'number_get', 'boolean_get', 'string_get',
        'string_changed', 'color_get', 'enum_get', 'list_length', 'list_get',
        'view_model_get', 'prop_equal', 'blob_seen', 'blob_changed',
        'vmi_identity', 'prop_identity', 'context_equal', 'context_identity',
    },
    'rive_artboard_v1': {
        'width', 'height', 'bounds', 'node_transform', 'node_world_transform',
        'node_live', 'node_bounds',
    },
    'rive_gpu_v1': {
        'pass_set_pipeline', 'pass_set_vertex_buffer', 'pass_set_index_buffer',
        'pass_set_bind_group', 'pass_set_viewport', 'pass_set_scissor',
        'pass_set_stencil_reference', 'pass_set_blend_color', 'pass_draw',
        'pass_draw_indexed', 'buffer_update', 'buffer_update_blob',
        'compute_pass_set_pipeline', 'compute_pass_dispatch',
        'pass_draw_indirect', 'compute_pass_dispatch_indirect',
    },
    'rive_mat4_v1': ALL_OPS,
    'rive_path_v1': ALL_OPS,
    'rive_measure_v1': ALL_OPS,
    'rive_paint_v1': ALL_OPS,
    'rive_shader_v1': ALL_OPS,
    'rive_buffer_v1': ALL_OPS,
    'rive_renderer_v1': ALL_OPS,
}

# A misspelled module would silently mark nothing leaf.
assert set(LEAF_OPS) <= {n['module'] for n in NAMESPACES}, (
    set(LEAF_OPS) - {n['module'] for n in NAMESPACES})

for _namespace in NAMESPACES:
    _names = {o['name'] for o in _namespace['ops']}
    _leaf = LEAF_OPS.get(_namespace['module'], set())
    _leaf = _names if _leaf is ALL_OPS else _leaf
    assert _leaf <= _names, (_namespace['module'], _leaf - _names)
    for _op in _namespace['ops']:
        _op['leaf'] = _op['name'] in _leaf
