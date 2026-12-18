/*
 * Exact, borrowed, synchronous K invocation. Native plans contain data only.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
module k;

namespace rtti {
    enum InvocationReason {
        VALID = 0; NOT_INVOKABLE = 1; UNSUPPORTED_NATIVE_ABI = 2;
        ARGUMENT_COUNT = 3; UNBOUND_ARGUMENT = 4; TYPE_MISMATCH = 5;
        NULL_NOT_ALLOWED = 6; CONST_VIOLATION = 7; OWNER_TAKE_FORBIDDEN = 8;
        DRAIN_FORBIDDEN = 9; DUPLICATE_CONSUMPTION = 10; RECEIVER_MISMATCH = 11;
        RESULT_TYPE_MISMATCH = 12; SOURCE_CHANGED = 13; INVALID_METADATA = 14;
        ALLOCATION_FAILED = 15;
    }

    enum InvocationDetail {
        NONE = 0; NO_SIGNATURE = 1; VISIBILITY = 2; DELETED = 3;
        UNRESOLVED = 4; NO_ENTRY = 5; FOREIGN = 6; INCOMPATIBLE_PROVIDER = 7;
        PRODUCER_METADATA_REQUIRED = 8; MALFORMED_MAPPING = 9; NATIVE_ABI = 10;
        DEFERRED_BY_VALUE_AGGREGATE_INPUT = 11;
        INCOMPLETE_S4_OWNER = 12; INCOMPLETE_S4_DRAIN = 13;
        INCOMPLETE_S4_NONTRIVIAL_RESULT = 14; INCOMPLETE_S4_ARRAY_RESULT = 15;
        INCOMPLETE_S4_DIRECT_RESULT = 16; INCOMPLETE_S4_I128 = 17;
        INCOMPLETE_S4_CONVERSION = 18; CAPABILITY = 19; AMBIGUOUS_PROJECTION = 20;
        VIRTUAL_BODY_REQUIRED = 21; RESULT_STORAGE = 22; NATIVE_ALLOCATION = 23;
        SOURCE_BINDING = 24; INCOMPLETE_S4_CALLABLE_RESULT = 25;
    }

    /** A snapshot report, not a lifetime lease or permission to skip later checks. */
    struct InvocationValidation {
    private:
        _reason : InvocationReason = InvocationReason::VALID;
        _detail : InvocationDetail = InvocationDetail::NONE;
        _index : int = -1;
        _expected : unsigned int = 0u;
        _actual : unsigned int = 0u;
    public:
        InvocationValidation() {}
        InvocationValidation(reason : InvocationReason, detail : InvocationDetail, index : int,
                             expected : unsigned int = 0u, actual : unsigned int = 0u)
            : _reason(reason), _detail(detail), _index(index), _expected(expected), _actual(actual) {}
        const isValid() : bool { return _reason == InvocationReason::VALID; }
        const getReason() : InvocationReason { return _reason; }
        const getDetail() : InvocationDetail { return _detail; }
        const getIndex() : int { return _index; }
        const getExpectedCount() : unsigned int { return _expected; }
        const getActualCount() : unsigned int { return _actual; }
    }

    class InvocationError : public FatalError {
    private:
        _detail : InvocationDetail;
        _index : int;
    public:
        InvocationError(report : const InvocationValidation&)
            : FatalError((int) report.getReason()), _detail(report.getDetail()),
              _index(report.getIndex()) {}
        const getReason() : InvocationReason { return (InvocationReason) getCode(); }
        const getDetail() : InvocationDetail { return _detail; }
        const getIndex() : int { return _index; }
    }

    /** The holder passed to onValue must not escape the callback's dynamic extent. */
    interface InvocationObserver {
        onVoid();
        onValue(value : const Argument&);
    }

    @ffi::Extern("C") private __k_invocation_prepare(signature : const NativeSignature?,
                                                   code : int*, index : int*) : const byte*;
    @ffi::Extern("C") private __k_invocation_frame(plan : const byte*, destination : byte*,
                                                 size : unsigned long, alignment : unsigned long,
                                                 code : int*) : byte*;
    @ffi::Extern("C") private __k_invocation_write(frame : byte*, index : unsigned int,
                                                 bytes : const byte*, size : unsigned long) : int;
    @ffi::Extern("C") private __k_invocation_pointer(frame : byte*, index : unsigned int,
                                                   pointer : const byte*) : int;
    @ffi::Extern("C") private __k_invocation_rearm_pointer(frame : byte*,
                                                         pointer : const byte*) : int;
    @ffi::Extern("C") private __k_invocation_array_count(header : const byte*, bits : unsigned int,
                                                       extent : unsigned long) : unsigned long;
    @ffi::Extern("C") private __k_invocation_owner(frame : byte*, index : unsigned int,
                                                 slot : byte*, expected : byte*,
                                                 pointer : const byte*) : int;
    @ffi::Extern("C") private __k_invocation_owner_view(frame : byte*, index : unsigned int,
                                                      slot : byte*, expected : byte*,
                                                      view : const byte*, destroy : byte*,
                                                      entry : const byte*, inherit : int) : int;
    @ffi::Extern("C") private __k_invocation_view_known(view : const byte*) : int;
    @ffi::Extern("C") private __k_invocation_failed_index(frame : byte*) : int;
    @ffi::Extern("C") private __k_invocation_execute(frame : byte*, entry : const byte*) : int;
    @ffi::Extern("C") private __k_invocation_result(frame : byte*) : byte*;
    @ffi::Extern("C") private __k_invocation_begin_disposal(frame : byte*) : int;
    @ffi::Extern("C") private __k_invocation_release(frame : byte*);
    @ffi::Extern("C") private __k_invocation_free(pointer : byte*);
    @ffi::Extern("C") private __k_invocation_require(code : int);
    @ffi::Extern("C") private __k_invocation_destructor(object : const byte*, root : byte*) : const byte*;
    @ffi::Extern("C") private __k_rtti_view_take(view : byte*) : byte*;
    @ffi::Extern("C") private __k_rtti_view_run(record : byte*);
    @ffi::Extern("C") private __k_rtti_view_finish(record : byte*);
    @ffi::Extern("C") private __k_invocation_load_pointer(slot : const byte*) : byte*;
    @ffi::Extern("C") private __k_invocation_store_pointer(slot : byte*, value : const byte*);
    @ffi::Extern("C") private __k_invocation_vtable(object : const byte*) : const byte*;
    @ffi::Extern("C") private __k_invocation_dynamic_type(object : const byte*) : const Type?;
    @ffi::Extern("C") private __k_invocation_project_step(object : byte*, offset : long,
                                                        load : int) : byte*;
    @ffi::Extern("C") private __k_invocation_cast_nominal(object : byte*,
                                                        source : const k::TypeInfo?,
                                                        target : const k::TypeInfo?) : byte*;

    private struct InvocationFrameGuard {
        public frame : byte* = null;
        ~InvocationFrameGuard() { __k_invocation_release(frame); }
    }

    private struct InvocationResultGuard {
        public frame : byte* = null;
        public destroy : byte* = null;
        public entry : const byte* = null;
        ~InvocationResultGuard() {
            if (destroy != null && __k_invocation_begin_disposal(frame) != 0)
                __k_invocation_execute(destroy, entry);
        }
    }

    private struct InvocationFreeGuard {
        public pointer : byte* = null;
        ~InvocationFreeGuard() { __k_invocation_free(pointer); }
    }

    private struct InvocationViewGuard {
        public record : byte* = null;
        ~InvocationViewGuard() { if (record != null) __k_rtti_view_finish(record); }
    }

    /* Releases the owner stored in one slot. The prepared destroy frame is re-pointed to each
       object, so one frame serves any number of owners without allocating. */
    private struct InvocationOwnerRelease {
        public static run(slot : byte*, destroy : byte*, entry : const byte*, mode : unsigned int) {
            object : byte* = __k_invocation_load_pointer(slot);
            if (object == null) return;
            __k_invocation_store_pointer(slot, null);
            if (mode == 1u) {
                __k_invocation_free(object);
                return;
            }
            if (mode == 2u) {
                taken : InvocationViewGuard;
                taken.record = __k_rtti_view_take(object);
                if (taken.record != null) {
                    __k_rtti_view_run(taken.record);
                    return;
                }
                released : InvocationFreeGuard;
                released.pointer = object;
                if (destroy != null) {
                    __k_invocation_require(__k_invocation_rearm_pointer(destroy, object));
                    __k_invocation_require(__k_invocation_execute(destroy, entry));
                }
                return;
            }
            root : byte* = null;
            dynamicEntry : const byte* = __k_invocation_destructor(object, (byte*) &root);
            released : InvocationFreeGuard;
            released.pointer = root;
            __k_invocation_require(__k_invocation_rearm_pointer(destroy, object));
            __k_invocation_require(__k_invocation_execute(destroy, dynamicEntry));
        }
    }

    /* A public observer take clears this same slot. Prepare every destroy frame before entry;
       disposal only fills the known receiver cell and calls the existing native D1. */
    private struct InvocationOwnerGuard {
        public frame : byte* = null;
        public destroy : byte* = null;
        public entry : const byte* = null;
        public mode : unsigned int = 0u;
        ~InvocationOwnerGuard() {
            if (mode == 0u || __k_invocation_begin_disposal(frame) == 0) return;
            InvocationOwnerRelease::run(__k_invocation_result(frame), destroy, entry, mode);
        }
    }

    /* Releases the stored prefix of one sized array, last element first, one leaf per _step().
       The compiler-synthesized drain() calls _step() until it reports done and keeps going when
       a step throws: the last exception thrown is the one rethrown, exactly as for an ordinary
       cleanup fault, with constant stack, no allocation and no cap on the extent. _step()
       records its progress before the leaf call, so a throwing leaf is never repeated. Only
       array type nesting recurses. A stored count above the static extent is a corrupted
       result and aborts; it is never clamped. */
    private struct InvocationArrayCursor {
        public destroy : byte* = null;
        public entry : const byte* = null;
        public mode : unsigned int = 0u;
        public address : byte* = null;
        /* A view is bound once at construction: it cannot be reseated afterwards. */
        public array : const Type? = null;
        public stride : unsigned long = 0uL;
        public dataOffset : unsigned long = 0uL;
        public remaining : unsigned long = 0uL;

        public InvocationArrayCursor(arrayType : const Type?, storage : byte*, destroyValue : byte*,
                                     entryValue : const byte*, modeValue : unsigned int)
            : destroy(destroyValue), entry(entryValue), mode(modeValue), address(storage),
              array(InvocationArrayCursor::strip(arrayType)) {
            stride = InvocationArrayCursor::strip(array->getElement())->getSize();
            dataOffset = array->getArrayDataOffset();
            remaining = __k_invocation_array_count(
                __k_invocation_project_step(storage, (long) array->getArrayLengthOffset(), 0),
                array->getArrayLengthBitWidth(), array->getExtent());
        }
        public static strip(input : const Type?, depth : unsigned int = 0u) : const Type? {
            if (input == null || depth >= 64u) return null;
            if (input->getKind() != TypeKind::CONST && input->getKind() != TypeKind::ALIAS) return input;
            return strip(input->getElement(), depth + 1u);
        }
        @annotations::Intrinsic("runtime::fault_tolerant_drain")
        public drain();
        private _step() : bool {
            if (remaining == 0uL) return false;
            --remaining;
            slot : byte* = __k_invocation_project_step(address,
                (long) (dataOffset + remaining * stride), 0);
            element : const Type? = strip(array->getElement());
            kind : TypeKind = element->getKind();
            if (kind == TypeKind::SIZED_ARRAY) {
                inner : InvocationArrayCursor(element, slot, destroy, entry, mode);
                inner.drain();
            } else if (kind == TypeKind::OWNER) {
                InvocationOwnerRelease::run(slot, destroy, entry, mode);
            } else {
                __k_invocation_require(__k_invocation_rearm_pointer(destroy, slot));
                __k_invocation_require(__k_invocation_execute(destroy, entry));
            }
            return true;
        }
    }

    /* Disposes a constructed resource-array result owned by the invocation frame. */
    private struct InvocationArrayGuard {
        public frame : byte* = null;
        public destroy : byte* = null;
        public entry : const byte* = null;
        public mode : unsigned int = 0u;
        public array : const Type? = null;
        public InvocationArrayGuard(arrayType : const Type?) : array(arrayType) {}
        ~InvocationArrayGuard() {
            if (frame == null || __k_invocation_begin_disposal(frame) == 0) return;
            cursor : InvocationArrayCursor(array, __k_invocation_result(frame), destroy, entry, mode);
            cursor.drain();
        }
    }

    private struct InvocationBinding {
        public address : byte* = null;
        public snapshot : byte* = null;
        public owner : byte* = null;
        /* Set when the owner is projected to a plain-struct base and needs a release record. */
        public view : const Type? = null;
        public pointer : bool = false;

        public InvocationBinding() {}
        public InvocationBinding(addressValue : byte*, snapshotValue : byte*, ownerValue : byte*,
                                 pointerValue : bool, viewValue : const Type?)
            : address(addressValue), snapshot(snapshotValue), owner(ownerValue),
              view(viewValue), pointer(pointerValue) {}
    }

    /* Selecting a body replaces this snapshot, not its immutable descriptor bindings. */
    private struct InvocationState {
        public body : const Signature? = null;
        public receiver : byte* = null;
        public receiverType : const Type? = null;
        public receiverSnapshot : byte* = null;
        public result : const Type? = null;
        public plan : const byte* = null;
        public destroy : const Signature? = null;
        public destroyPlan : const byte* = null;
        /* 0 value, 1 free-only owner, 2 plain-struct owner, 3 virtual owner. */
        public release : unsigned int = 0u;
        /* The destructor-bearing struct or owner at the bottom of a resource-array result. */
        public leaf : const Type? = null;

        public InvocationState() {}
        public InvocationState(bodyValue : const Signature?, receiverValue : byte*,
                               receiverTypeValue : const Type?, snapshotValue : byte*,
                               resultValue : const Type?, destroyValue : const Signature? = null,
                               releaseValue : unsigned int = 0u, leafValue : const Type? = null)
            : body(bodyValue), receiver(receiverValue), receiverType(receiverTypeValue),
              receiverSnapshot(snapshotValue), result(resultValue), destroy(destroyValue),
              release(releaseValue), leaf(leafValue) {}
    }

    private struct Invocation {
        private static _unqualified(t : const Type?) : const Type? {
            return Argument::_unqualified(t);
        }
        private static _same(a : const Type?, b : const Type?, depth : unsigned int = 0u) : bool {
            if (Argument::_sameType(a, b)) return true;
            if (a == null || b == null || depth >= 64u) return false;
            kind : TypeKind = a->getKind();
            if (kind != b->getKind()) return false;
            if (kind == TypeKind::CONST || _addresser(a)
                || kind == TypeKind::ARRAY || kind == TypeKind::SIZED_ARRAY)
                return a->getExtent() == b->getExtent()
                    && _same(a->getElement(), b->getElement(), depth + 1u);
            if (kind != TypeKind::CALLABLE) return false;
            return a->getDetail() == b->getDetail()
                && _same(a->getReturnType(), b->getReturnType(), depth + 1u)
                && _sameList(a->getParameterTypes(), b->getParameterTypes(), depth + 1u)
                && _sameList(a->getThrowsTypes(), b->getThrowsTypes(), depth + 1u);
        }
        private static _sameList(a : const Type?[]?, b : const Type?[]?, depth : unsigned int) : bool {
            an : unsigned int = 0u;
            bn : unsigned int = 0u;
            if (a != null) an = a->size;
            if (b != null) bn = b->size;
            if (an != bn || an > 65536u) return false;
            i : unsigned int = 0u;
            while (i < an) {
                if (!_same(a[i], b[i], depth)) return false;
                ++i;
            }
            return true;
        }
        private static _trusted(t : const Type?, depth : unsigned int = 0u) : bool {
            if (t == null || !t->isResolved() || depth >= 64u) return false;
            kind : TypeKind = t->getKind();
            if (kind == TypeKind::VOID || kind == TypeKind::PRIMITIVE) return true;
            if (kind == TypeKind::CONST || _addresser(t)
                || kind == TypeKind::ARRAY || kind == TypeKind::SIZED_ARRAY)
                return _trusted(t->getElement(), depth + 1u);
            if (kind == TypeKind::CALLABLE || kind == TypeKind::MEMBER_CALLABLE) {
                if (!_trusted(t->getReturnType(), depth + 1u)) return false;
                parameters : const Type?[]? = t->getParameterTypes();
                if (parameters != null) {
                    if (parameters->size > 65536u) return false;
                    i : unsigned int = 0u;
                    while (i < parameters->size) {
                        if (!_trusted(parameters[i], depth + 1u)) return false;
                        ++i;
                    }
                }
                thrown : const Type?[]? = t->getThrowsTypes();
                if (thrown != null) {
                    if (thrown->size > 65536u) return false;
                    i : unsigned int = 0u;
                    while (i < thrown->size) {
                        if (!_trusted(thrown[i], depth + 1u)) return false;
                        ++i;
                    }
                }
                return kind != TypeKind::MEMBER_CALLABLE || _trusted(t->getMemberOf(), depth + 1u);
            }
            identity : const NominalIdentity? = t->getNominalIdentity();
            if (identity == null || !identity->hasResolvedProducer()) return false;
            if (kind == TypeKind::ALIAS || kind == TypeKind::ENUM)
                return _trusted(t->getElement(), depth + 1u);
            return kind == TypeKind::STRUCT || kind == TypeKind::CLASS
                || kind == TypeKind::INTERFACE || kind == TypeKind::ANNOTATION || kind == TypeKind::UNION;
        }
        private static _representation(t : const Type?, depth : unsigned int = 0u) : const Type? {
            if (t == null || depth >= 64u) return null;
            if (t->getKind() != TypeKind::CONST && t->getKind() != TypeKind::ALIAS) return t;
            return _representation(t->getElement(), depth + 1u);
        }
        private static _scalarRepresentation(input : const Type?) : const Type? {
            t : const Type? = _representation(input);
            if (t != null && t->getKind() == TypeKind::ENUM)
                return _representation(t->getElement());
            return t;
        }
        private static _addresser(t : const Type?) : bool {
            if (t == null) return false;
            kind : TypeKind = t->getKind();
            return kind == TypeKind::REFERENCE || kind == TypeKind::VIEW
                || kind == TypeKind::LINK || kind == TypeKind::POINTER
                || kind == TypeKind::OWNER || kind == TypeKind::DRAIN;
        }
        private static _pointerPair(value : const NativeValue?) : bool {
            if (value == null || value->getKind() != NativeKind::AGGREGATE
                || value->getSize() != 16uL || value->getAlignment() != 8uL
                || value->getExtent() != 0uL) return false;
            fields : const NativeValue?[]? = value->getFields();
            if (fields == null || fields->size != 2u) return false;
            i : unsigned int = 0u;
            while (i < 2u) {
                field : const NativeValue? = fields[i];
                if (field == null || field->getKind() != NativeKind::POINTER
                    || field->getBitWidth() != 64u
                    || field->getOffset() != (unsigned long) i * 8uL) return false;
                ++i;
            }
            return true;
        }
        private static _aggregate(t : const Type?) : bool {
            if (t == null) return false;
            kind : TypeKind = t->getKind();
            return kind == TypeKind::STRUCT || kind == TypeKind::CLASS
                || kind == TypeKind::INTERFACE || kind == TypeKind::ANNOTATION
                || kind == TypeKind::UNION || kind == TypeKind::ARRAY
                || kind == TypeKind::SIZED_ARRAY || kind == TypeKind::CALLABLE
                || kind == TypeKind::MEMBER_CALLABLE;
        }
        private static _readonlyReferent(t : const Type?) : bool {
            if (t == null) return true;
            if (t->getKind() == TypeKind::CONST) return true;
            if (t->getKind() == TypeKind::ARRAY || t->getKind() == TypeKind::SIZED_ARRAY)
                return _readonlyReferent(t->getElement());
            return false;
        }
        private static _compatibleReferent(sourceType : const Type?, targetType : const Type?) : bool {
            source : const Type? = _unqualified(sourceType);
            target : const Type? = _unqualified(targetType);
            if (_same(source, target)) return true;
            if (source == null || target == null) return false;
            sourceArray : bool = source->getKind() == TypeKind::ARRAY
                || source->getKind() == TypeKind::SIZED_ARRAY;
            targetArray : bool = target->getKind() == TypeKind::ARRAY
                || target->getKind() == TypeKind::SIZED_ARRAY;
            if (!sourceArray || !targetArray) return false;
            if (target->getKind() == TypeKind::SIZED_ARRAY
                && (source->getKind() != TypeKind::SIZED_ARRAY
                    || source->getExtent() != target->getExtent())) return false;
            return _same(_unqualified(source->getElement()), _unqualified(target->getElement()))
                && (!_readonlyReferent(source->getElement()) || _readonlyReferent(target->getElement()));
        }
        private static _nativeMatches(value : const NativeValue?, exact : const Type?) : bool {
            representation : const Type? = _representation(exact);
            if (representation == null || value == null || !_trusted(representation)) return false;
            semantic : const Type? = _scalarRepresentation(representation);
            if (semantic == null) return false;
            if (!semantic->hasLayout() || value->getSize() != semantic->getSize()
                || value->getAlignment() != semantic->getAlignment()) return false;
            if (_addresser(semantic)) return value->getKind() == NativeKind::POINTER
                && value->getBitWidth() == 64u;
            if (semantic->getKind() == TypeKind::CALLABLE) return _pointerPair(value);
            if (semantic->getKind() != TypeKind::PRIMITIVE) return false;
            primitive : PrimitiveKind = semantic->getPrimitiveKind();
            if (primitive == PrimitiveKind::FLOAT || primitive == PrimitiveKind::DOUBLE)
                return value->getKind() == NativeKind::FLOAT
                    && value->getBitWidth() == (unsigned int) (semantic->getSize() * 8uL);
            bits : unsigned int = (unsigned int) (semantic->getSize() * 8uL);
            if (primitive == PrimitiveKind::BOOL) bits = 1u;
            return value->getKind() == NativeKind::INTEGER && value->getBitWidth() == bits;
        }
        private static _address(argument : const Argument&) : byte* {
            if (!argument.isBound()) return null;
            if (argument._indirect) return __k_invocation_load_pointer(argument._slot);
            return argument._slot;
        }
        private static _recipe(address : byte*, recipe : const ReceiverProjection?) : byte* {
            if (address == null || recipe == null) return null;
            if (!recipe->isIndirect())
                return __k_invocation_project_step(address, recipe->getDelta(), 0);
            steps : const ReceiverStep?[]? = recipe->getSteps();
            if (steps == null || steps->size > 64u) return null;
            i : unsigned int = 0u;
            while (i < steps->size) {
                step : const ReceiverStep? = steps[i];
                if (step == null || step->getOffset() > 9223372036854775807uL) return null;
                load : int = 0;
                if (step->loadsPointer()) load = 1;
                address = __k_invocation_project_step(address, (long) step->getOffset(), load);
                if (address == null) return null;
                ++i;
            }
            return address;
        }
        private static _project(address : byte*, sourceType : const Type?, targetType : const Type?,
                                depth : unsigned int = 0u) : byte* {
            source : const Type? = _unqualified(sourceType);
            target : const Type? = _unqualified(targetType);
            if (address == null || source == null || target == null || depth >= 64u) return null;
            if (_same(source, target)) return address;
            projections : const Projection?[]? = source->getProjections();
            if (projections == null || projections->size > 65536u) return null;
            selected : byte* = null;
            i : unsigned int = 0u;
            while (i < projections->size) {
                projection : const Projection? = projections[i];
                if (projection != null && (projection->getFlags() & 3u) == 0u) {
                    base : byte* = _recipe(address, projection->getRecipe());
                    candidate : byte* = _project(base, projection->getTarget(), target, depth + 1u);
                    if (candidate != null) {
                        if (selected != null && selected != candidate) return null;
                        selected = candidate;
                    }
                }
                ++i;
            }
            /* Complete-object cast maps cannot validate live virtual-base links
               while a base constructor runs inside a larger object. */
            if (selected != null && source->getNominalType() != null && target->getNominalType() != null
                && (source->getKind() == TypeKind::CLASS || source->getKind() == TypeKind::INTERFACE)
                && !_crossesVirtual(source, target)) {
                mapped : byte* = __k_invocation_cast_nominal(address,
                    source->getNominalType(), target->getNominalType());
                if (mapped != null && mapped != selected) return null;
            }
            return selected;
        }
        private static _crossesVirtual(sourceType : const Type?, targetType : const Type?,
                                       depth : unsigned int = 0u) : bool {
            source : const Type? = _unqualified(sourceType);
            target : const Type? = _unqualified(targetType);
            if (source == null || target == null || depth >= 64u || _same(source, target)) return false;
            projections : const Projection?[]? = source->getProjections();
            if (projections == null || projections->size > 65536u) return false;
            i : unsigned int = 0u;
            while (i < projections->size) {
                projection : const Projection? = projections[i];
                if (projection != null && (projection->getFlags() & 3u) == 0u
                    && _publicPaths(projection->getTarget(), target, depth + 1u) != 0u) {
                    recipe : const ReceiverProjection? = projection->getRecipe();
                    if ((recipe != null && recipe->isIndirect())
                        || _crossesVirtual(projection->getTarget(), target, depth + 1u)) return true;
                }
                ++i;
            }
            return false;
        }
        private static _publicPaths(sourceType : const Type?, targetType : const Type?,
                                    depth : unsigned int = 0u) : unsigned int {
            source : const Type? = _unqualified(sourceType);
            target : const Type? = _unqualified(targetType);
            if (source == null || target == null || depth >= 64u) return 0u;
            if (_same(source, target)) return 1u;
            projections : const Projection?[]? = source->getProjections();
            if (projections == null || projections->size > 65536u) return 0u;
            paths : unsigned int = 0u;
            i : unsigned int = 0u;
            while (i < projections->size) {
                projection : const Projection? = projections[i];
                if (projection != null && (projection->getFlags() & 3u) == 0u) {
                    paths += _publicPaths(projection->getTarget(), target, depth + 1u);
                    if (paths > 1u) {
                        /* Class/interface bases are shared virtual subobjects in K.
                           Struct bases remain independent physical subobjects. */
                        if (source->getKind() == TypeKind::CLASS || source->getKind() == TypeKind::INTERFACE)
                            return 1u;
                        return 2u;
                    }
                }
                ++i;
            }
            return paths;
        }
        private static _nativeFailure(code : int, index : int) : InvocationValidation {
            if (code == 4)
                return InvocationValidation(InvocationReason::ALLOCATION_FAILED,
                    InvocationDetail::NATIVE_ALLOCATION, index);
            if (code == 2)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::NATIVE_ABI, index);
            if (code == 3)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::INCOMPLETE_S4_DIRECT_RESULT, index);
            if (code == 6)
                return InvocationValidation(InvocationReason::SOURCE_CHANGED,
                    InvocationDetail::SOURCE_BINDING, index);
            return InvocationValidation(InvocationReason::INVALID_METADATA,
                InvocationDetail::MALFORMED_MAPPING, index);
        }
        private static _binding(argument : const Argument&, formal : const Type?,
                                index : int, binding : InvocationBinding&) : InvocationValidation {
            if (!argument.isBound())
                return InvocationValidation(InvocationReason::UNBOUND_ARGUMENT, InvocationDetail::NONE, index);
            if (!_trusted(argument._logical) || !_trusted(argument._binding)
                || !_trusted(argument._referent) || !_trusted(formal))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, index);
            if (!argument.canRead() || (argument._indirect && !argument.canReadSlot()))
                return InvocationValidation(InvocationReason::CONST_VIOLATION, InvocationDetail::CAPABILITY, index);
            actual : const Type? = _unqualified(argument._logical);
            destination : const Type? = _unqualified(formal);
            representation : const Type? = _representation(destination);
            if (representation == null)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, index);
            if (representation->getKind() == TypeKind::OWNER) {
                /* Taking needs the original owner slot, never a value copy of it. */
                if (!argument.canTakeOwner() || !argument._indirect)
                    return InvocationValidation(InvocationReason::OWNER_TAKE_FORBIDDEN,
                        InvocationDetail::CAPABILITY, index);
                actualOwner : const Type? = _representation(actual);
                if (actualOwner == null || actualOwner->getKind() != TypeKind::OWNER)
                    return InvocationValidation(InvocationReason::TYPE_MISMATCH, InvocationDetail::NONE, index);
                /* Array owners transport the same single owner pointer (to the array header). Their
                   size/element conversions are later work, so only the exact array type binds. */
                if ((_array(_unqualified(representation->getElement()))
                    || _array(_unqualified(actualOwner->getElement())))
                    && !_same(_unqualified(representation->getElement()),
                              _unqualified(actualOwner->getElement())))
                    return InvocationValidation(InvocationReason::TYPE_MISMATCH,
                        InvocationDetail::INCOMPLETE_S4_CONVERSION, index);
            } else if (representation->getKind() == TypeKind::DRAIN) {
                /* A drain is a permission, never an implicit ownership transfer. */
                if (!argument.canDrain())
                    return InvocationValidation(InvocationReason::DRAIN_FORBIDDEN, InvocationDetail::CAPABILITY, index);
                actualDrain : const Type? = _representation(actual);
                if (actualDrain == null || actualDrain->getKind() != TypeKind::DRAIN)
                    return InvocationValidation(InvocationReason::TYPE_MISMATCH, InvocationDetail::NONE, index);
            }
            if (!_addresser(representation)) {
                if (_aggregate(representation))
                    return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                        InvocationDetail::DEFERRED_BY_VALUE_AGGREGATE_INPUT, index);
                if (!_same(actual, destination))
                    return InvocationValidation(InvocationReason::TYPE_MISMATCH,
                        InvocationDetail::INCOMPLETE_S4_CONVERSION, index);
                binding.address = argument._slot;
                binding.snapshot = _address(argument);
                return InvocationValidation();
            }
            /* Strong aliases are nominal even when their representation is a pointer. */
            if (destination->getKind() == TypeKind::ALIAS && !_same(actual, destination))
                return InvocationValidation(InvocationReason::TYPE_MISMATCH, InvocationDetail::NONE, index);
            source : const Type? = _representation(actual);
            sourceReferent : const Type? = argument._referent;
            targetReferent : const Type? = representation->getElement();
            if (source == null || targetReferent == null)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, index);
            if (!_readonlyReferent(targetReferent)
                && (_readonlyReferent(sourceReferent) || !argument.canMutate()))
                return InvocationValidation(InvocationReason::CONST_VIOLATION, InvocationDetail::CAPABILITY, index);
            if (_addresser(source) && (source->getKind() == TypeKind::REFERENCE
                || source->getKind() == TypeKind::VIEW)
                && (representation->getKind() == TypeKind::LINK
                    || representation->getKind() == TypeKind::POINTER))
                return InvocationValidation(InvocationReason::TYPE_MISMATCH,
                    InvocationDetail::INCOMPLETE_S4_CONVERSION, index);
            address : byte* = _address(argument);
            binding.snapshot = address;
            binding.pointer = true;
            if (address == null && (representation->getKind() == TypeKind::REFERENCE
                || representation->getKind() == TypeKind::LINK
                || representation->getKind() == TypeKind::DRAIN))
                return InvocationValidation(InvocationReason::NULL_NOT_ALLOWED, InvocationDetail::NONE, index);
            if (!_compatibleReferent(sourceReferent, targetReferent)) {
                if (!_aggregate(_unqualified(sourceReferent))
                    || !_aggregate(_unqualified(targetReferent)))
                    return InvocationValidation(InvocationReason::TYPE_MISMATCH, InvocationDetail::NONE, index);
                if (address == null) {
                    if (_publicPaths(sourceReferent, targetReferent) != 1u)
                        return InvocationValidation(InvocationReason::TYPE_MISMATCH,
                            InvocationDetail::AMBIGUOUS_PROJECTION, index);
                } else {
                    address = _project(address, sourceReferent, targetReferent);
                    if (address == null)
                        return InvocationValidation(InvocationReason::TYPE_MISMATCH,
                            InvocationDetail::AMBIGUOUS_PROJECTION, index);
                }
            }
            binding.address = address;
            if (representation->getKind() == TypeKind::OWNER) {
                binding.owner = argument._slot;
                /* A plain struct has no virtual destructor, so the callee's native release
                   would free and destroy through the projected base. A record keeps the
                   actual complete object for that release (dynamic invocation only). */
                actualSource : const Type? = _unqualified(sourceReferent);
                actualTarget : const Type? = _unqualified(targetReferent);
                if (address != null && actualSource != null && actualTarget != null
                    && actualTarget->getKind() == TypeKind::STRUCT
                    && !_same(actualSource, actualTarget)) {
                    /* The language forbids class <-> struct inheritance (error 0x0605, classes.md
                       "Enforcement rules"), so only a struct source can project to a struct
                       target. Forged or imported metadata claiming otherwise fails closed
                       instead of releasing through a wrong static destructor. */
                    if (actualSource->getKind() != TypeKind::STRUCT)
                        return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                            InvocationDetail::INCOMPLETE_S4_OWNER, index);
                    binding = InvocationBinding(binding.address, binding.snapshot, binding.owner,
                                                binding.pointer, actualSource);
                }
            }
            return InvocationValidation();
        }
        private static _array(t : const Type?) : bool {
            if (t == null) return false;
            return t->getKind() == TypeKind::ARRAY || t->getKind() == TypeKind::SIZED_ARRAY;
        }
        private static _destructor(value : const Type?) : const Lifecycle? {
            lifecycle : const Lifecycle?[]? = value->getLifecycle();
            if (lifecycle == null || lifecycle->size > 65536u) return null;
            found : int = -1;
            i : unsigned int = 0u;
            while (i < lifecycle->size) {
                entry : const Lifecycle? = lifecycle[i];
                if (entry != null && entry->getOperation() == 0u) {
                    if (found >= 0) return null;
                    found = (int) i;
                }
                ++i;
            }
            if (found < 0) return null;
            return lifecycle[(unsigned int) found];
        }
        private static _destroyer(value : const Type?) : const Signature? {
            entry : const Lifecycle? = _destructor(value);
            if (entry == null || (entry->getFlags() & 7u) != 0u) return null;
            body : const Signature? = entry->getSignature();
            if (body == null || body->getEligibility() != Eligibility::DIRECT
                || body->getEntry() == null || body->getArity() != 0u
                || body->getReceiver() == null
                || !_same(_unqualified(body->getReceiver()->getType()), _unqualified(value)))
                return null;
            native : const NativeSignature? = body->getNative();
            if (native == null || native->getResultIndex() >= 0 || native->getReceiverIndex() != 0
                || native->getResult() == null) return null;
            arguments : const NativeValue?[]? = native->getArguments();
            if (arguments == null || arguments->size != 1u || arguments[0] == null
                || arguments[0]->getLogicalIndex() != -2
                || arguments[0]->getKind() != NativeKind::POINTER
                || arguments[0]->requiresReceiverProjection()) return null;
            kind : NativeKind = native->getResult()->getKind();
            if (kind != NativeKind::VOID && kind != NativeKind::POINTER) return null;
            return body;
        }
        /* The complete type of a projected plain-struct owner must be releasable by its actual D1. */
        private static _viewDisposal(source : const Type?, index : int) : InvocationValidation {
            if (source == null || (!source->hasTrivialAggregateDestruction()
                                   && _destroyer(source) == null))
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::INCOMPLETE_S4_OWNER, index);
            return InvocationValidation();
        }
        /* Stages one projected owner. Every fallible resource is prepared before the
           record is adopted; the table owns it afterwards, never this frame. */
        private static _stageView(frame : byte*, index : unsigned int, logical : int,
                                  binding : InvocationBinding&) : int {
            holder : InvocationFrameGuard;
            entry : const byte* = null;
            inherit : int = __k_invocation_view_known(binding.snapshot);
            if (inherit == 0 && !binding.view->hasTrivialAggregateDestruction()) {
                destroy : const Signature? = _destroyer(binding.view);
                if (destroy == null)
                    throw InvocationError(_viewDisposal(null, logical));
                native : const NativeSignature? = destroy->getNative();
                size : unsigned long = native->getResultSize();
                alignment : unsigned long = native->getResultAlignment();
                if (native->getResult()->getSize() > size) size = native->getResult()->getSize();
                if (native->getResult()->getAlignment() > alignment)
                    alignment = native->getResult()->getAlignment();
                if (alignment == 0uL) alignment = 1uL;
                code : int = 0;
                index2 : int = -1;
                plan : const byte* = __k_invocation_prepare(native, &code, &index2);
                if (code != 0 || plan == null) throw InvocationError(_nativeFailure(code, logical));
                holder.frame = __k_invocation_frame(plan, null, size, alignment, &code);
                if (code != 0 || holder.frame == null)
                    throw InvocationError(_nativeFailure(code, logical));
                code = __k_invocation_pointer(holder.frame, 0u, binding.snapshot);
                if (code != 0) throw InvocationError(_nativeFailure(code, logical));
                entry = destroy->getEntry();
            }
            status : int = __k_invocation_owner_view(frame, index, binding.owner, binding.snapshot,
                                                     binding.address, holder.frame, entry, inherit);
            if (status == 0) holder.frame = null;
            return status;
        }
        private static _disposal(result : const Type?) : const Signature? {
            value : const Type? = _representation(result);
            if (value == null) return null;
            if (value->getKind() == TypeKind::OWNER)
                return _ownerDestroyer(value, _ownerMode(value));
            if (value->getKind() == TypeKind::SIZED_ARRAY) {
                leaf : const Type? = _arrayLeaf(value);
                if (leaf == null) return null;
                if (leaf->getKind() == TypeKind::OWNER)
                    return _ownerDestroyer(leaf, _ownerMode(leaf));
                return _destroyer(leaf);
            }
            // Unions accepted by _plainValue own nothing to destroy.
            if (value->getKind() != TypeKind::STRUCT
                || value->hasTrivialAggregateDestruction()) return null;
            return _destroyer(value);
        }
        private static _ownerMode(owner : const Type?) : unsigned int {
            referent : const Type? = _scalarRepresentation(owner->getElement());
            if (referent == null) return 0u;
            kind : TypeKind = referent->getKind();
            if (kind == TypeKind::PRIMITIVE) return 1u;
            if (kind == TypeKind::STRUCT) {
                if (referent->hasTrivialAggregateDestruction() || _destroyer(referent) != null)
                    return 2u;
                return 0u;
            }
            if (kind == TypeKind::CLASS || kind == TypeKind::INTERFACE
                || kind == TypeKind::ANNOTATION) {
                destroy : const Signature? = _destroyer(referent);
                if (destroy != null && destroy->getNative()->getResult()->getKind() == NativeKind::POINTER)
                    return 3u;
            }
            return 0u;
        }
        private static _ownerDestroyer(owner : const Type?, mode : unsigned int) : const Signature? {
            referent : const Type? = _representation(owner->getElement());
            if (mode == 3u) return _destroyer(referent);
            if (mode == 2u && !referent->hasTrivialAggregateDestruction()) return _destroyer(referent);
            return null;
        }
        private static _ownerResult(owner : const Type?) : InvocationValidation {
            referent : const Type? = _scalarRepresentation(owner->getElement());
            if (referent == null)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, -3);
            kind : TypeKind = referent->getKind();
            if (kind == TypeKind::ARRAY || kind == TypeKind::SIZED_ARRAY)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::INCOMPLETE_S4_ARRAY_RESULT, -3);
            if (kind == TypeKind::CALLABLE || kind == TypeKind::MEMBER_CALLABLE)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::INCOMPLETE_S4_CALLABLE_RESULT, -3);
            if ((kind == TypeKind::STRUCT && !referent->hasTrivialAggregateDestruction())
                || kind == TypeKind::CLASS || kind == TypeKind::INTERFACE
                || kind == TypeKind::ANNOTATION) {
                declared : const Lifecycle? = _destructor(referent);
                if (declared != null && (declared->getFlags() & 4u) != 0u)
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                        InvocationDetail::DELETED, -3);
                if (declared != null && (declared->getFlags() & 3u) != 0u)
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                        InvocationDetail::VISIBILITY, -3);
            }
            if (_ownerMode(owner) == 0u)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::INCOMPLETE_S4_OWNER, -3);
            return InvocationValidation();
        }
        /* The destructor-bearing struct or owner under nested sized arrays, else null. */
        private static _arrayLeaf(input : const Type?, depth : unsigned int = 0u) : const Type? {
            current : const Type? = _representation(input);
            if (current == null || depth >= 64u) return null;
            if (current->getKind() == TypeKind::SIZED_ARRAY) return _arrayLeaf(current->getElement(), depth + 1u);
            if (current->getKind() == TypeKind::OWNER) return current;
            if (current->getKind() == TypeKind::STRUCT && !current->hasTrivialAggregateDestruction())
                return current;
            return null;
        }
        /* The array leaf of a sized-array result, null for any other result. */
        private static _resultLeaf(result : const Type?) : const Type? {
            if (result == null || result->getKind() != TypeKind::SIZED_ARRAY) return null;
            return _arrayLeaf(result);
        }
        /* Validates one array level's header and element storage, then descends. Disposal walks the
           stored prefix by these offsets, so bad layout metadata must fail before target entry.
           A zero-sized element (a destructor-only struct) has stride 0: every element shares the
           data address and only the stored count bounds the walk. */
        private static _resourceArray(input : const Type?, depth : unsigned int = 0u) : InvocationValidation {
            if (depth >= 64u)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, -3);
            array : const Type? = _representation(input);
            if (array == null || array->getKind() != TypeKind::SIZED_ARRAY)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                    InvocationDetail::INCOMPLETE_S4_ARRAY_RESULT, -3);
            if (!_trusted(array))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, -3);
            element : const Type? = _representation(array->getElement());
            if (element == null || !_trusted(element))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, -3);
            size : unsigned long = array->getSize();
            extent : unsigned long = array->getExtent();
            stride : unsigned long = element->getSize();
            dataOffset : unsigned long = array->getArrayDataOffset();
            lengthOffset : unsigned long = array->getArrayLengthOffset();
            bits : unsigned int = array->getArrayLengthBitWidth();
            if (!array->hasLayout() || !element->hasLayout()
                || (bits != 8u && bits != 16u && bits != 32u && bits != 64u)
                || (bits == 8u && extent > 255uL) || (bits == 16u && extent > 65535uL)
                || (bits == 32u && extent > 4294967295uL)
                || lengthOffset > size || (unsigned long) (bits / 8u) > size - lengthOffset
                || dataOffset > size || (stride != 0uL && extent > (size - dataOffset) / stride))
                return InvocationValidation(InvocationReason::INVALID_METADATA,
                    InvocationDetail::RESULT_STORAGE, -3);
            kind : TypeKind = element->getKind();
            if (kind == TypeKind::SIZED_ARRAY) return _resourceArray(element, depth + 1u);
            if (kind == TypeKind::OWNER) return _ownerResult(element);
            if (kind == TypeKind::STRUCT && !element->hasTrivialAggregateDestruction()) {
                declared : const Lifecycle? = _destructor(element);
                if (declared != null && (declared->getFlags() & 4u) != 0u)
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::DELETED, -3);
                if (declared != null && (declared->getFlags() & 3u) != 0u)
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::VISIBILITY, -3);
                if (_destroyer(element) != null) return InvocationValidation();
            }
            return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                InvocationDetail::INCOMPLETE_S4_ARRAY_RESULT, -3);
        }
        // Eligible trivial structs remain opaque leaves.
        private static _plainValue(input : const Type?, depth : unsigned int = 0u) : InvocationValidation {
            if (depth >= 64u)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, -3);
            if (!_trusted(input))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, -3);
            value : const Type? = _scalarRepresentation(input);
            if (value == null)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, -3);
            kind : TypeKind = value->getKind();
            if (kind == TypeKind::PRIMITIVE
                || (kind == TypeKind::STRUCT && value->hasTrivialAggregateDestruction()))
                return InvocationValidation();
            if (kind == TypeKind::SIZED_ARRAY) return _plainValue(value->getElement(), depth + 1u);
            if (kind == TypeKind::UNION) {
                alternatives : const UnionAlternative?[]? = value->getAlternatives();
                if (alternatives == null)
                    return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, -3);
                i : unsigned int = 0u;
                while (i < alternatives->size) {
                    alternative : const UnionAlternative? = alternatives[i];
                    if (alternative == null)
                        return InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::UNRESOLVED, -3);
                    report : InvocationValidation = _plainValue(alternative->getType(), depth + 1u);
                    if (!report.isValid()) return report;
                    ++i;
                }
                return InvocationValidation();
            }
            return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT, -3);
        }
        private static _resultCheck(result : const Type?, native : const NativeSignature?,
                                    expected : const Type?, destination : byte*,
                                    size : unsigned long, alignment : unsigned long) : InvocationValidation {
            if (!_trusted(result))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, -3);
            if (expected != null && (!_trusted(expected)
                || !_same(_unqualified(result), _unqualified(expected))))
                return InvocationValidation(InvocationReason::RESULT_TYPE_MISMATCH, InvocationDetail::NONE, -3);
            value : const Type? = _representation(result);
            if (value == null || native == null)
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::UNRESOLVED, -3);
            kind : TypeKind = value->getKind();
            detail : InvocationDetail = InvocationDetail::NONE;
            sret : bool = _aggregate(value) && kind != TypeKind::CALLABLE;
            if (kind == TypeKind::OWNER) {
                ownerReport : InvocationValidation = _ownerResult(value);
                if (!ownerReport.isValid()) return ownerReport;
            } else if (kind == TypeKind::DRAIN)
                detail = InvocationDetail::INCOMPLETE_S4_DRAIN;
            else if (kind == TypeKind::ARRAY)
                detail = InvocationDetail::INCOMPLETE_S4_ARRAY_RESULT;
            else if (kind == TypeKind::MEMBER_CALLABLE
                     || (kind == TypeKind::CALLABLE && value->getDetail() == 5u))
                detail = InvocationDetail::INCOMPLETE_S4_CALLABLE_RESULT;
            else if (sret) {
                if (kind == TypeKind::SIZED_ARRAY || kind == TypeKind::UNION) {
                    plain : InvocationValidation = _plainValue(value);
                    if (!plain.isValid()) {
                        if (plain.getDetail() != InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT)
                            return plain;
                        detail = InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT;
                        if (kind == TypeKind::SIZED_ARRAY) {
                            resource : InvocationValidation = _resourceArray(value);
                            if (!resource.isValid()) return resource;
                            detail = InvocationDetail::NONE;
                        }
                    }
                } else if (!value->hasTrivialAggregateDestruction()) {
                    declared : const Lifecycle? = _destructor(value);
                    if (declared != null && (declared->getFlags() & 4u) != 0u)
                        return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                            InvocationDetail::DELETED, -3);
                    if (declared != null && (declared->getFlags() & 3u) != 0u)
                        return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                            InvocationDetail::VISIBILITY, -3);
                    if (_disposal(result) == null)
                        detail = InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT;
                }
                if (detail == InvocationDetail::NONE && native->getResultIndex() < 0)
                    detail = InvocationDetail::INCOMPLETE_S4_DIRECT_RESULT;
            }
            if (detail != InvocationDetail::NONE)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI, detail, -3);
            if ((native->getResultIndex() >= 0) != sret
                || native->getResult() == null
                || (kind == TypeKind::VOID && native->getResult()->getKind() != NativeKind::VOID))
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::RESULT_STORAGE, -3);
            if (kind != TypeKind::VOID && (!value->hasLayout()
                || value->getSize() != native->getResultSize()
                || value->getAlignment() > native->getResultAlignment()))
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::RESULT_STORAGE, -3);
            if (native->getResultIndex() < 0 && kind != TypeKind::VOID
                && !_nativeMatches(native->getResult(), result))
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::RESULT_STORAGE, -3);
            if (expected != null && kind != TypeKind::VOID
                && (destination == null || size != value->getSize()
                    || alignment < native->getResultAlignment()))
                return InvocationValidation(InvocationReason::RESULT_TYPE_MISMATCH,
                    InvocationDetail::RESULT_STORAGE, -3);
            return InvocationValidation();
        }
        private static _receiver(argument : const Argument&, contract : const Receiver?,
                                 binding : InvocationBinding&) : InvocationValidation {
            if (contract == null || !argument.isBound())
                return InvocationValidation(InvocationReason::RECEIVER_MISMATCH, InvocationDetail::NONE, -2);
            if (!_trusted(argument._referent) || !_trusted(contract->getType()))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, -2);
            if (!argument.canRead() || (argument._indirect && !argument.canReadSlot())
                || ((contract->getFlags() & 1u) == 0u && !argument.canMutate()))
                return InvocationValidation(InvocationReason::CONST_VIOLATION, InvocationDetail::CAPABILITY, -2);
            binding.snapshot = _address(argument);
            if (binding.snapshot == null)
                return InvocationValidation(InvocationReason::NULL_NOT_ALLOWED, InvocationDetail::NONE, -2);
            binding.address = _project(binding.snapshot, argument._referent, contract->getType());
            if (binding.address == null)
                return InvocationValidation(InvocationReason::RECEIVER_MISMATCH,
                    InvocationDetail::AMBIGUOUS_PROJECTION, -2);
            return InvocationValidation();
        }
        private static _preflight(function : const k::Function&, receiver : const Argument&,
                                  hasReceiver : bool, arguments : const Argument[]&,
                                  expected : const Type?, destination : byte*,
                                  size : unsigned long, alignment : unsigned long,
                                  state : InvocationState&) : InvocationValidation {
            requested : const Signature? = function.getSignature();
            if (requested == null)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::NO_SIGNATURE, -1);
            if (function.getVisibility() != Visibility::PUBLIC)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::VISIBILITY, -1);
            eligibility : Eligibility = requested->getEligibility();
            if (eligibility == Eligibility::DELETED)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::DELETED, -1);
            if (eligibility == Eligibility::UNRESOLVED)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::UNRESOLVED, -1);
            if (eligibility == Eligibility::NO_ENTRY)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::NO_ENTRY, -1);
            if (eligibility == Eligibility::UNSUPPORTED_ABI)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI, InvocationDetail::NATIVE_ABI, -1);
            if (eligibility == Eligibility::FOREIGN)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::FOREIGN, -1);
            if (eligibility == Eligibility::PRODUCER_METADATA_REQUIRED)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::PRODUCER_METADATA_REQUIRED, -1);
            if (eligibility == Eligibility::INCOMPATIBLE_PROVIDER)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::INCOMPATIBLE_PROVIDER, -1);
            if (arguments.size != requested->getArity())
                return InvocationValidation(InvocationReason::ARGUMENT_COUNT, InvocationDetail::NONE, -1,
                    requested->getArity(), arguments.size);
            types : const Type?[]? = requested->getParameterTypes();
            if ((types == null && arguments.size != 0u)
                || (types != null && types->size != arguments.size))
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, -1);
            parameters : const k::Parameter?[]? = function.getParameters();
            if ((parameters == null && arguments.size != 0u)
                || (parameters != null && parameters->size != arguments.size))
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, -1);
            receiverBinding : InvocationBinding;
            if ((requested->getReceiver() != null) != hasReceiver)
                return InvocationValidation(InvocationReason::RECEIVER_MISMATCH, InvocationDetail::NONE, -2);
            if (hasReceiver) {
                report : InvocationValidation = _receiver(receiver, requested->getReceiver(), receiverBinding);
                if (!report.isValid()) return report;
            }
            phase : InvocationValidation;
            i : unsigned int = 0u;
            while (i < arguments.size) {
                if (parameters[i] == null || parameters[i]->getPosition() != i
                    || !_same(parameters[i]->getType(), types[i]))
                    return InvocationValidation(InvocationReason::INVALID_METADATA,
                        InvocationDetail::MALFORMED_MAPPING, (int) i);
                binding : InvocationBinding;
                report : InvocationValidation = _binding(arguments[i], types[i], (int) i, binding);
                /* A source that already carries a release record inherits it. */
                if (report.isValid() && binding.view != null
                    && __k_invocation_view_known(binding.snapshot) == 0)
                    report = _viewDisposal(binding.view, (int) i);
                if (!report.isValid()) {
                    if (report.getReason() != InvocationReason::UNSUPPORTED_NATIVE_ABI) return report;
                    if (phase.isValid()) phase = report;
                }
                formal : const Type? = _representation(types[i]);
                if (formal != null && formal->getKind() == TypeKind::OWNER) {
                    j : unsigned int = 0u;
                    while (j < i) {
                        previous : const Type? = _representation(types[j]);
                        /* Only owner takes are exclusive. A drain is a plain address plus a permission
                           (ordinary `f(#x, #x)` is legal), and an owner slot may be the first field
                           of a drained object without sharing a source slot. */
                        if (previous != null && previous->getKind() == TypeKind::OWNER
                            && arguments[j]._indirect == arguments[i]._indirect
                            && arguments[j]._slot == arguments[i]._slot)
                            return InvocationValidation(InvocationReason::DUPLICATE_CONSUMPTION,
                                InvocationDetail::SOURCE_BINDING, (int) i);
                        ++j;
                    }
                }
                ++i;
            }
            if (!phase.isValid()) return phase;
            if (hasReceiver) {
                state = InvocationState(requested, receiverBinding.address,
                    requested->getReceiver()->getType(), receiverBinding.snapshot, requested->getReturnType());
            } else {
                state = InvocationState(requested, receiverBinding.address,
                    null, receiverBinding.snapshot, requested->getReturnType());
            }
            if (hasReceiver && (requested->getReceiver()->getFlags() & 2u) != 0u) {
                source : const Type? = requested->getReceiver()->getType();
                if (source == null || (source->getKind() != TypeKind::CLASS
                    && source->getKind() != TypeKind::INTERFACE))
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                        InvocationDetail::VIRTUAL_BODY_REQUIRED, -2);
                dynamic : const Type? = __k_invocation_dynamic_type(state.receiver);
                table : const byte* = __k_invocation_vtable(state.receiver);
                if (!_trusted(dynamic) || dynamic->hasExternalVirtualBodies())
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                        InvocationDetail::PRODUCER_METADATA_REQUIRED, -2);
                bodies : const VirtualBody?[]? = dynamic->getVirtualBodies();
                selectedIndex : int = -1;
                if (bodies != null) {
                    if (bodies->size > 65536u)
                        return InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::VIRTUAL_BODY_REQUIRED, -2);
                    i = 0u;
                    while (i < bodies->size) {
                        body : const VirtualBody? = bodies[i];
                        if (body != null && _same(body->getSource(), source)
                            && body->getVtable() == table
                            && body->getSlot() == (unsigned int) requested->getReceiver()->getSlot()) {
                            if (selectedIndex >= 0 && bodies[(unsigned int) selectedIndex] != body)
                                return InvocationValidation(InvocationReason::INVALID_METADATA,
                                    InvocationDetail::VIRTUAL_BODY_REQUIRED, -2);
                            selectedIndex = (int) i;
                        }
                        ++i;
                    }
                }
                if (selectedIndex < 0)
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                        InvocationDetail::VIRTUAL_BODY_REQUIRED, -2);
                selected : const VirtualBody? = bodies[(unsigned int) selectedIndex];
                if (selected == null || selected->getBody() == null
                    || !_trusted(selected->getReceiver()))
                    return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                        InvocationDetail::VIRTUAL_BODY_REQUIRED, -2);
                state = InvocationState(selected->getBody(),
                    _recipe(state.receiver, selected->getProjection()), selected->getReceiver(),
                    state.receiverSnapshot, state.result);
                if (state.receiver == null)
                    return InvocationValidation(InvocationReason::RECEIVER_MISMATCH,
                        InvocationDetail::VIRTUAL_BODY_REQUIRED, -2);
                if (state.body->getArity() != requested->getArity())
                    return InvocationValidation(InvocationReason::INVALID_METADATA,
                        InvocationDetail::MALFORMED_MAPPING, -1);
                bodyTypes : const Type?[]? = state.body->getParameterTypes();
                if ((bodyTypes == null && arguments.size != 0u)
                    || (bodyTypes != null && bodyTypes->size != arguments.size))
                    return InvocationValidation(InvocationReason::INVALID_METADATA,
                        InvocationDetail::MALFORMED_MAPPING, -1);
                i = 0u;
                while (i < arguments.size) {
                    if (!_same(types[i], bodyTypes[i]))
                        return InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::MALFORMED_MAPPING, (int) i);
                    ++i;
                }
            }
            native : const NativeSignature? = state.body->getNative();
            report : InvocationValidation = _resultCheck(state.result, native, expected, destination, size, alignment);
            if (!report.isValid()) return report;
            actualResult : const Type? = state.body->getReturnType();
            if (!_trusted(actualResult))
                return InvocationValidation(InvocationReason::NOT_INVOKABLE,
                    InvocationDetail::PRODUCER_METADATA_REQUIRED, -3);
            if (!_same(native->getResult()->getType(), actualResult))
                return InvocationValidation(InvocationReason::INVALID_METADATA,
                    InvocationDetail::RESULT_STORAGE, -3);
            if (!_same(_unqualified(actualResult), _unqualified(state.result))) {
                actualPointer : const Type? = _representation(actualResult);
                declaredPointer : const Type? = _representation(state.result);
                if (actualPointer == null || declaredPointer == null
                    || !_addresser(actualPointer) || !_addresser(declaredPointer)
                    || actualPointer->getKind() == TypeKind::OWNER
                    || actualPointer->getKind() != declaredPointer->getKind()
                    || (actualPointer->getElement()->getKind() == TypeKind::CONST
                        && declaredPointer->getElement()->getKind() != TypeKind::CONST)
                    || _publicPaths(actualPointer->getElement(), declaredPointer->getElement()) != 1u)
                    return InvocationValidation(InvocationReason::INVALID_METADATA,
                        InvocationDetail::RESULT_STORAGE, -3);
            }
            if (state.body->getEntry() == null)
                return InvocationValidation(InvocationReason::NOT_INVOKABLE, InvocationDetail::NO_ENTRY, -1);
            if (state.body->getEligibility() != Eligibility::DIRECT)
                return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI, InvocationDetail::NATIVE_ABI, -1);
            nativeArguments : const NativeValue?[]? = native->getArguments();
            count : unsigned int = 0u;
            if (nativeArguments != null) count = nativeArguments->size;
            if ((native->getReceiverIndex() >= 0) != hasReceiver
                || count != arguments.size + (unsigned int) hasReceiver
                    + (unsigned int) (native->getResultIndex() >= 0))
                return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, -1);
            i = 0u;
            while (i < count) {
                value : const NativeValue? = nativeArguments[i];
                if (value == null)
                    return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, -1);
                logical : int = value->getLogicalIndex();
                if (logical == -1) {
                    if (!_same(value->getType(), actualResult))
                        return InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::RESULT_STORAGE, -3);
                } else if (logical >= 0) {
                    if ((unsigned int) logical >= arguments.size)
                        return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, -1);
                    if (!value->requiresReceiverProjection() && !_same(value->getType(), types[(unsigned int) logical]))
                        return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, logical);
                    if (!_nativeMatches(value, value->getType()))
                        return InvocationValidation(InvocationReason::INVALID_METADATA, InvocationDetail::MALFORMED_MAPPING, logical);
                    nativeFormal : const Type? = _representation(types[(unsigned int) logical]);
                    ownerFormal : bool = nativeFormal != null && nativeFormal->getKind() == TypeKind::OWNER;
                    calleeOwned : bool = (value->getFlags() & 64u) != 0u;
                    /* Only a producer-declared callee-cleanup cell may carry a moved owner. */
                    if (ownerFormal && (!calleeOwned || value->requiresReceiverProjection()))
                        return InvocationValidation(InvocationReason::UNSUPPORTED_NATIVE_ABI,
                            InvocationDetail::INCOMPLETE_S4_OWNER, logical);
                    if (!ownerFormal && calleeOwned)
                        return InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::MALFORMED_MAPPING, logical);
                    if (value->requiresReceiverProjection()) {
                        if (logical != 0)
                            return InvocationValidation(InvocationReason::INVALID_METADATA,
                                InvocationDetail::MALFORMED_MAPPING, logical);
                        projected : InvocationBinding;
                        report = _binding(arguments[(unsigned int) logical], value->getType(), logical, projected);
                        if (!report.isValid()) return report;
                    }
                } else if (logical == -2) {
                    receiverType : const Type? = _representation(value->getType());
                    if (!_nativeMatches(value, value->getType()) || !_addresser(receiverType))
                        return InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::MALFORMED_MAPPING, -2);
                    if (!_readonlyReferent(receiverType->getElement()) && !receiver.canMutate())
                        return InvocationValidation(InvocationReason::CONST_VIOLATION,
                            InvocationDetail::CAPABILITY, -2);
                    if (_project(state.receiver, state.receiverType, receiverType->getElement()) == null)
                        return InvocationValidation(InvocationReason::RECEIVER_MISMATCH,
                            InvocationDetail::AMBIGUOUS_PROJECTION, -2);
                }
                ++i;
            }
            code : int = 0;
            index : int = -1;
            ownerType : const Type? = _representation(state.result);
            releaseMode : unsigned int = 0u;
            leaf : const Type? = _resultLeaf(ownerType);
            if (ownerType != null && ownerType->getKind() == TypeKind::OWNER)
                releaseMode = _ownerMode(ownerType);
            else if (leaf != null && leaf->getKind() == TypeKind::OWNER)
                releaseMode = _ownerMode(leaf);
            state = InvocationState(state.body, state.receiver, state.receiverType,
                state.receiverSnapshot, state.result, _disposal(state.result), releaseMode, leaf);
            state.plan = __k_invocation_prepare(native, &code, &index);
            if (code != 0 || state.plan == null) {
                if (index >= 0 && (unsigned int) index < count) {
                    index = nativeArguments[(unsigned int) index]->getLogicalIndex();
                    if (index == -1) index = -3;
                }
                return _nativeFailure(code, index);
            }
            if (state.destroy != null) {
                state.destroyPlan = __k_invocation_prepare(state.destroy->getNative(), &code, &index);
                if (code != 0 || state.destroyPlan == null) return _nativeFailure(code, -3);
            }
            return InvocationValidation();
        }
        /* Runs the staged call. Its disposal guards may throw from their destructors; that abandons
           the locals declared before them, so the caller owns every frame and scratch buffer. */
        private static _run(state : InvocationState&, receiver : const Argument&, hasReceiver : bool,
                            arguments : const Argument[]&, destination : byte*,
                            observer : InvocationObserver*, snapshots : byte*[],
                            bindings : InvocationBinding[], frame : byte*, destroyFrame : byte*) {
            native : const NativeSignature? = state.body->getNative();
            types : const Type?[]? = state.body->getParameterTypes();
            values : const NativeValue?[]? = native->getArguments();
            count : unsigned int = 0u;
            if (values != null) count = values->size;
            code : int = 0;
            report : InvocationValidation;
            disposal : InvocationResultGuard;
            ownerDisposal : InvocationOwnerGuard;
            arrayDisposal : InvocationArrayGuard(state.result);
            if (destroyFrame != null) {
                if (state.leaf != null) {
                    arrayDisposal.destroy = destroyFrame;
                    arrayDisposal.entry = state.destroy->getEntry();
                } else if (state.release == 0u) {
                    disposal.frame = frame;
                    disposal.destroy = destroyFrame;
                    disposal.entry = state.destroy->getEntry();
                } else {
                    ownerDisposal.destroy = destroyFrame;
                    ownerDisposal.entry = state.destroy->getEntry();
                }
            }
            /* The array guard is armed last: only a frame whose destroy frame is ready disposes. */
            if (state.leaf != null && destination == null) {
                arrayDisposal.frame = frame;
                arrayDisposal.mode = state.release;
            } else if (state.release != 0u && destination == null) {
                ownerDisposal.frame = frame;
                ownerDisposal.mode = state.release;
            }
            i : unsigned int = 0u;
            while (i < count) {
                value : const NativeValue? = values[i];
                logical : int = value->getLogicalIndex();
                if (logical == -1) {
                    code = __k_invocation_pointer(frame, i, __k_invocation_result(frame));
                } else if (logical == -2) {
                    address : byte* = state.receiver;
                    if (value->requiresReceiverProjection()) {
                        target : const Type? = _representation(value->getType());
                        address = _project(address, state.receiverType, target->getElement());
                    }
                    if (address == null)
                        throw InvocationError(InvocationValidation(InvocationReason::RECEIVER_MISMATCH,
                            InvocationDetail::AMBIGUOUS_PROJECTION, -2));
                    code = __k_invocation_pointer(frame, i, address);
                } else {
                    ordinal : unsigned int = (unsigned int) logical;
                    if (value->requiresReceiverProjection())
                        report = _binding(arguments[ordinal], value->getType(), logical, bindings[i]);
                    else
                        report = _binding(arguments[ordinal], types[ordinal], logical, bindings[i]);
                    if (!report.isValid()) throw InvocationError(report);
                    if (bindings[i].owner != null && bindings[i].view != null)
                        code = _stageView(frame, i, logical, bindings[i]);
                    else if (bindings[i].owner != null)
                        code = __k_invocation_owner(frame, i, bindings[i].owner,
                                                    bindings[i].snapshot, bindings[i].address);
                    else if (bindings[i].pointer)
                        code = __k_invocation_pointer(frame, i, bindings[i].address);
                    else
                        code = __k_invocation_write(frame, i, bindings[i].address, value->getSize());
                }
                if (code != 0) throw InvocationError(_nativeFailure(code, logical));
                ++i;
            }
            if (hasReceiver && _address(receiver) != state.receiverSnapshot)
                throw InvocationError(InvocationValidation(InvocationReason::SOURCE_CHANGED,
                    InvocationDetail::SOURCE_BINDING, -2));
            i = 0u;
            while (i < count) {
                logical : int = values[i]->getLogicalIndex();
                if (logical >= 0 && _address(arguments[(unsigned int) logical])
                    != snapshots[(unsigned int) logical])
                    throw InvocationError(InvocationValidation(InvocationReason::SOURCE_CHANGED,
                        InvocationDetail::SOURCE_BINDING, logical));
                ++i;
            }
            /* Owner slots are verified and cleared inside the native commit, right before entry. */
            code = __k_invocation_execute(frame, state.body->getEntry());
            /* 6: a source slot or release record changed; 5: a release-record key collision. */
            if (code == 6 || (code == 5 && __k_invocation_failed_index(frame) >= 0)) {
                failed : int = __k_invocation_failed_index(frame);
                if (failed >= 0 && (unsigned int) failed < count)
                    failed = values[(unsigned int) failed]->getLogicalIndex();
                throw InvocationError(_nativeFailure(code, failed));
            }
            if (code != 0) throw InvocationError(_nativeFailure(code, -1));
            resultAddress : byte* = __k_invocation_result(frame);
            if (!_same(_unqualified(state.body->getReturnType()), _unqualified(state.result))) {
                actual : const Type? = _representation(state.body->getReturnType());
                declared : const Type? = _representation(state.result);
                pointer : byte* = __k_invocation_load_pointer(resultAddress);
                if (pointer != null) {
                    pointer = _project(pointer, actual->getElement(), declared->getElement());
                    if (pointer == null)
                        throw InvocationError(InvocationValidation(InvocationReason::INVALID_METADATA,
                            InvocationDetail::RESULT_STORAGE, -3));
                }
                __k_invocation_store_pointer(resultAddress, pointer);
            }
            if (observer != null) {
                if (state.result->getKind() == TypeKind::VOID) observer->onVoid();
                else {
                    representation : const Type? = _representation(state.result);
                    if (_addresser(representation)) {
                        referent : const Type? = representation->getElement();
                        capabilities : unsigned int = 5u;
                        if (representation->getKind() == TypeKind::OWNER)
                            capabilities = 45u;
                        if (referent->getKind() != TypeKind::CONST)
                            capabilities = capabilities | 2u;
                        holder : Argument(resultAddress, state.result, referent, 2u, capabilities, true);
                        observer->onValue(holder);
                    } else {
                        holder : Argument(resultAddress, state.result, state.result, 5u, 1u, false);
                        observer->onValue(holder);
                    }
                }
            }
        }
        private static _execute(function : const k::Function&, receiver : const Argument&,
                                hasReceiver : bool, arguments : const Argument[]&,
                                expected : const Type?, destination : byte*,
                                size : unsigned long, alignment : unsigned long,
                                observer : InvocationObserver*) {
            state : InvocationState;
            report : InvocationValidation = _preflight(function, receiver, hasReceiver, arguments,
                expected, destination, size, alignment, state);
            if (!report.isValid()) throw InvocationError(report);
            snapshots : byte*[]! = new byte*[arguments.size];
            observed : unsigned int = 0u;
            while (observed < arguments.size) {
                snapshots[observed] = _address(arguments[observed]);
                ++observed;
            }
            native : const NativeSignature? = state.body->getNative();
            values : const NativeValue?[]? = native->getArguments();
            count : unsigned int = 0u;
            if (values != null) count = values->size;
            bindings : InvocationBinding[]! = new InvocationBinding[count];
            code : int = 0;
            guard : InvocationFrameGuard;
            resultAlignment : unsigned long = native->getResultAlignment();
            if (resultAlignment == 0uL) resultAlignment = 1uL;
            guard.frame = __k_invocation_frame(state.plan, destination, native->getResultSize(),
                                              resultAlignment, &code);
            if (code != 0 || guard.frame == null) throw InvocationError(_nativeFailure(code, -1));
            destroyGuard : InvocationFrameGuard;
            if (state.destroy != null && destination == null) {
                destroyNative : const NativeSignature? = state.destroy->getNative();
                destroySize : unsigned long = destroyNative->getResultSize();
                destroyAlignment : unsigned long = destroyNative->getResultAlignment();
                if (destroyNative->getResult()->getSize() > destroySize)
                    destroySize = destroyNative->getResult()->getSize();
                if (destroyNative->getResult()->getAlignment() > destroyAlignment)
                    destroyAlignment = destroyNative->getResult()->getAlignment();
                if (destroyAlignment == 0uL) destroyAlignment = 1uL;
                destroyGuard.frame = __k_invocation_frame(state.destroyPlan, null, destroySize,
                                                         destroyAlignment, &code);
                if (code != 0 || destroyGuard.frame == null)
                    throw InvocationError(_nativeFailure(code, -3));
                destroyReceiver : byte* = null;
                if (state.release == 0u && state.leaf == null)
                    destroyReceiver = __k_invocation_result(guard.frame);
                code = __k_invocation_pointer(destroyGuard.frame, 0u, destroyReceiver);
                if (code != 0) throw InvocationError(_nativeFailure(code, -3));
            }
            /* The disposal guards may throw from their destructors, which abandons the locals declared
               before them. They live in _run so that the frame guards above are always released. */
            _run(state, receiver, hasReceiver, arguments, destination, observer, snapshots, bindings,
                 guard.frame, destroyGuard.frame);
        }
    public:
        static validate(function : const k::Function&, receiver : const Argument&,
                        hasReceiver : bool, arguments : const Argument[]&) : InvocationValidation {
            state : InvocationState;
            return _preflight(function, receiver, hasReceiver, arguments, null, null, 0uL, 0uL, state);
        }
        static invoke(function : const k::Function&, receiver : const Argument&, hasReceiver : bool,
                      arguments : const Argument[]&, observer : InvocationObserver*) {
            _execute(function, receiver, hasReceiver, arguments, null, null, 0uL, 0uL, observer);
        }
        static into(function : const k::Function&, receiver : const Argument&, hasReceiver : bool,
                    arguments : const Argument[]&, expected : const Type?, destination : byte*,
                    size : unsigned long, alignment : unsigned long) {
            _execute(function, receiver, hasReceiver, arguments, expected, destination, size, alignment, null);
        }
    }
}
