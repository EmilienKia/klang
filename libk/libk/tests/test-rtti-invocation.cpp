/*
 * Direct actual-body invocation through the production K engine.
 * Copyright 2026 Emilien Kia
 * SPDX-License-Identifier: Apache-2.0
 */
#include <catch2/catch_all.hpp>
#include "helpers.hpp"
#include "gen/gen_invocation.hpp"
#include "model/mangler.hpp"
#include "rtti_invocation.h"
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <array>
#include <set>
#include <string>
#include <thread>
#include <pthread.h>
#include <vector>

namespace {
constexpr std::string_view source = R"K(
    module rtti_invocation;
    currentUnit : const Unit* = null;
    calls : int = 0;
    descriptorEvaluations : int = 0;
    arrayEvaluations : int = 0;
    defaults : int = 0;
    drops : int = 0;
    marker : int = 0;
    @ffi::Extern("C") private k_invocation_plan_count() : unsigned long;
    @ffi::Extern("C") private k_invocation_live_frames() : unsigned long;
    @ffi::Extern("C") private k_invocation_fail_allocation_after(count : long);
    @ffi::Extern("C") private k_invocation_swap_before_commit(armed : int);
    @ffi::Extern("C") private k_invocation_view_records() : unsigned long;
    @ffi::Extern("C") private k_invocation_view_mask() : unsigned long;
    setUnit(unit : const Unit&) { currentUnit = &unit; }
    lookup(functions : const Function?[]?, name : const char[]&) : const Function& {
        if (functions != null) {
            i : unsigned int = 0u;
            while (i < functions->size) {
                candidate : const Function? = functions[i];
                if (String(candidate->getName()) == String(name)) return *candidate;
                ++i;
            }
        }
        throw FatalError(999);
    }
    find(name : const char[]&) : const Function& {
        return lookup(currentUnit->getFunctions(), name);
    }
    countedDescriptor() : const Function& {
        ++descriptorEvaluations;
        return find("intIdentity");
    }
    countedArray(arguments : const Argument[]&) : const Argument[]& {
        ++arrayEvaluations;
        return arguments;
    }
    getCalls() : int { return calls; }
    enum Color { RED = 3; BLUE = 9; }
    typedef Strong : int;
    typedef OtherStrong : int;
    boolIdentity(value : bool) : bool { ++calls; return value; }
    byteIdentity(value : byte) : byte { ++calls; return value; }
    ubyteIdentity(value : unsigned byte) : unsigned byte { ++calls; return value; }
    shortIdentity(value : short) : short { ++calls; return value; }
    ushortIdentity(value : unsigned short) : unsigned short { ++calls; return value; }
    intIdentity(value : int) : int { ++calls; return value; }
    uintIdentity(value : unsigned int) : unsigned int { ++calls; return value; }
    longIdentity(value : long) : long { ++calls; return value; }
    ulongIdentity(value : unsigned long) : unsigned long { ++calls; return value; }
    charIdentity(value : char) : char { ++calls; return value; }
    floatIdentity(value : float) : float { ++calls; return value; }
    doubleIdentity(value : double) : double { ++calls; return value; }
    enumIdentity(value : Color) : Color { ++calls; return value; }
    strongIdentity(value : Strong) : Strong { ++calls; return value; }
    addOne(value : int) : int { ++calls; return value + 1; }
    zero() { ++calls; }
    nullPointer() : int* { ++calls; return null; }
    readReference(value : const int&) : int { ++calls; return value; }
    writeLink(value : int+) { ++calls; *value = 71; }
    readPointer(value : const int*) : int {
        ++calls;
        if (value == null) return -1;
        return *value;
    }
    arrayLength(value : const int[]&) : int { ++calls; return (int) value.size; }
    packed(value... : int&) : int { ++calls; return (int) value.size; }
    defaultValue() : int { ++defaults; return 41; }
    defaulted(value : int = defaultValue()) : int { ++calls; return value; }
    consume(value : int!) { ++calls; }
    consumeTwice(first : int!, second : int!) { ++calls; }
    phaseThenDuplicates(value : long long, first : int!, second : int!) { ++calls; }
    drainValue(value : int#) { ++calls; }
    struct Pair {
        public first : long;
        public second : int;
        Pair(a : long, b : int) : first(a), second(b) {}
    }
    struct Nontrivial { ~Nontrivial() { ++drops; } }
    lastDropped : int = 0;
    drops77 : int = 0;
    boomArmed : bool = false;
    struct Tracked {
        public id : int;
        Tracked(value : int) : id(value) {}
        public const readId() : int { return id; }
        public const failRead() : int { throw ProbeError(97); }
        ~Tracked() { ++drops; lastDropped = id; if (id == 77) ++drops77; }
    }
    struct Wrapper { public inner : Tracked; Wrapper(value : int) : inner(value) {} }
    aggregateInput(value : Pair) { ++calls; }
    wide(value : long long) { ++calls; }
    wideResult() : long long { ++calls; return 1LL; }
    arrayResult() : int[2] { ++calls; result : int[2]{3, 4}; return result; }
    callableResult() : !():int { ++calls; return null; }
    alias Fn : *(int):int;
    alias NominalParameterFn : *(Strong):int;
    alias NominalResultFn : *(int):Strong;
    plusThree(value : int) : int { ++calls; return value + 3; }
    freeCallable() : Fn { ++calls; return plusThree; }
    boundCallable() : Fn { ++calls; return service.compute; }
    nullCallable() : Fn { ++calls; return null; }
    fpStep(h : unsigned long, v : unsigned long) : unsigned long {
        x : unsigned long = h ^ v;
        return (x << 7) | (x >> 57);
    }
    fpLane(h : unsigned long, v : long) : unsigned long { return fpStep(h, (unsigned long) v); }
    fpReal(h : unsigned long, v : double) : unsigned long { return fpStep(h, (unsigned long) (long) v); }
    fpWide(h : unsigned long, w : unsigned long long) : unsigned long {
        return fpStep(fpStep(h, (unsigned long) w), (unsigned long) (w >> 64));
    }
    makeWide(hi : long, lo : long) : unsigned long long {
        high : unsigned long long = (unsigned long long) (unsigned long) hi;
        low : unsigned long long = (unsigned long long) (unsigned long) lo;
        return (high << 64) | low;
    }
    wideValue(index : int) : unsigned long long {
        if (index == 0) return makeWide(-5L, 1000003L);
        if (index == 1) return makeWide(-9223372036854775807L - 1L, 0L);
        if (index == 2) return makeWide(9223372036854775807L, -1L);
        return makeWide(-1L, -2L);
    }
    wlane0(w : unsigned long long, t : int) : unsigned long {
        return fpLane(fpWide((unsigned long) 40503, w), (long) t);
    }
    wlane4(a : long, b : long, c : long, d : long, w : unsigned long long, t : int) : unsigned long {
        h : unsigned long = fpLane(fpLane(fpLane(fpLane((unsigned long) 40503, a), b), c), d);
        return fpLane(fpWide(h, w), (long) t);
    }
    wlane5(a : long, b : long, c : long, d : long, e : long,
           w : unsigned long long, t : int) : unsigned long {
        h : unsigned long = fpLane(fpLane(fpLane(fpLane(fpLane((unsigned long) 40503, a), b), c), d), e);
        return fpLane(fpWide(h, w), (long) t);
    }
    wlaneSigned5(a : long, b : long, c : long, d : long, e : long,
                 s : long long, t : int) : unsigned long {
        return wlane5(a, b, c, d, e, (unsigned long long) s, t);
    }
    wlane6(a : long, b : long, c : long, d : long, e : long, f : long,
           w : unsigned long long, t : int) : unsigned long {
        h : unsigned long = fpLane(fpLane(fpLane(fpLane(fpLane(fpLane((unsigned long) 40503, a), b), c), d), e), f);
        return fpLane(fpWide(h, w), (long) t);
    }
    wlaneTwo(a : long, b : long, c : long, w1 : unsigned long long,
             w2 : unsigned long long, t : int) : unsigned long {
        h : unsigned long = fpLane(fpLane(fpLane((unsigned long) 40503, a), b), c);
        return fpLane(fpWide(fpWide(h, w1), w2), (long) t);
    }
    wlaneSse(x : double, a : long, b : long, c : long, d : long, e : long,
             w : unsigned long long, t : int) : unsigned long {
        h : unsigned long = fpReal((unsigned long) 40503, x);
        h = fpLane(fpLane(fpLane(fpLane(fpLane(h, a), b), c), d), e);
        return fpLane(fpWide(h, w), (long) t);
    }
    wlaneSret(a : long, b : long, c : long, d : long, w : unsigned long long, t : int) : Pair {
        return Pair((long) wlane4(a, b, c, d, w, t), t);
    }
    wideEcho(a : long, w : unsigned long long) : unsigned long long { return w + (unsigned long long) a; }
    wideNegate(s : long long) : long long { return -s; }
    ownerResult() : int! { ++calls; return new int(1); }
    nontrivialResult() : Nontrivial { ++calls; result : Nontrivial; return result; }
    pairResult(seed : int) : Pair { ++calls; return Pair(1000L + seed, seed + 2); }
    class Service {
        public bias : int = 20;
        public Service() {}
        public static staticValue(value : int) : int { ++calls; return value + 9; }
        public compute(value : int) : int { ++calls; marker = 1; return bias + value; }
        public final nonvirtual(value : int) : int { ++calls; marker = 7; return bias + value + 200; }
        public makePair(value : int) : Pair { ++calls; return Pair((long) bias, value); }
        public wlaneMember(a : long, b : long, c : long, d : long,
                           w : unsigned long long, t : int) : unsigned long {
            return wlane5((long) bias, a, b, c, d, w, t);
        }
        public forwarded(value : int) : int -> serviceProvider;
    }
    serviceProvider(self : Service&, value : int) : int {
        ++calls; marker = 2; return self.bias + value + 100;
    }
    memberProvider(self : Service&, value : int) : int -> Service::compute;
    class Padding {
        public padding : long = 123L;
        public Padding() {}
        public paddingValue() : int { return (int) padding; }
    }
    class Derived : public Padding, public Service {
        public Derived() {}
        public override compute(value : int) : int {
            ++calls; marker = 3; return 500 + value;
        }
    }
    abstract class Abstract {
        public abstract score(value : int) : int;
    }
    class Concrete : public Padding, public Abstract {
        public Concrete() {}
        public override score(value : int) : int { ++calls; marker = 4; return 600 + value; }
    }
    interface Scored {
        score(value : int) : int;
    }
    class ScoredImpl : public Padding, public Scored {
        public ScoredImpl() {}
        public override score(value : int) : int { ++calls; marker = 8; return 900 + value; }
    }
    class Root {
        public Root() {}
        public score(value : int) : int { ++calls; marker = 5; return 700 + value; }
    }
    class Left : public Root { public Left() {} }
    class Right : public Root { public Right() {} }
    class Repeated : public Left, public Right { public Repeated() {} }
    class VirtualLeft : public Root { public VirtualLeft() {} }
    class VirtualRight : public Root { public VirtualRight() {} }
    class Diamond : public VirtualLeft, public VirtualRight {
        public Diamond() {}
        public override score(value : int) : int { ++calls; marker = 6; return 800 + value; }
    }
    class Guarded : protected Root { public Guarded() {} }
    service : Service;
    derived : Derived;
    concrete : Concrete;
    scored : ScoredImpl;
    repeated : Repeated;
    diamond : Diamond;
    guarded : Guarded;
    class Offsets : public Padding, public Service {
        public extra : int = 31;
        public Offsets() { bias = 44; }
        public override compute(value : int) : int {
            ++calls; marker = 10; return bias + extra + value + (int) padding;
        }
        public override makePair(value : int) : Pair {
            ++calls; return Pair((long) bias + padding, extra + value);
        }
    }
    struct PhaseLog {
        public tagOrdinary : int = -1;
        public tagReflected : int = -2;
        public ownOrdinary : int = -1;
        public ownReflected : int = -2;
        public reason : int = 0;
        public detail : int = 0;
        public viewReflected : int = -2;
        public midTagOrdinary : int = -1;
        public midTagReflected : int = -2;
    }
    phaseArmed : bool = false;
    phaseRootCtors : int = 0;
    phaseRootDtors : int = 0;
    phaseSharedRoot : bool = false;
    logRootCtor : PhaseLog;
    logMidCtor : PhaseLog;
    logLeafCtor : PhaseLog;
    logLeafDtor : PhaseLog;
    logMidDtor : PhaseLog;
    logRootDtor : PhaseLog;
    class PhaseRoot {
        public rootBias : int = 1000;
        public PhaseRoot() {
            self : PhaseRoot& = this;
            if (phaseArmed) ++phaseRootCtors;
            phaseProbeRoot(self, logRootCtor);
        }
        ~PhaseRoot() {
            self : PhaseRoot& = this;
            if (phaseArmed) ++phaseRootDtors;
            phaseProbeRoot(self, logRootDtor);
        }
        public tag(value : int) : int { return rootBias + value; }
    }
    class PhaseMid : public Padding, public PhaseRoot {
        public midBias : int = 2000;
        public midOwn : int = 2500;
        public PhaseMid() { self : PhaseMid& = this; phaseProbeMid(self, logMidCtor); }
        ~PhaseMid() { self : PhaseMid& = this; phaseProbeMid(self, logMidDtor); }
        public override tag(value : int) : int { return midBias + value; }
        public own(value : int) : int { return midOwn + value; }
    }
    class PhaseSibling : public PhaseRoot {
        public PhaseSibling() {}
        ~PhaseSibling() {}
    }
    class PhaseLeaf : public PhaseMid, public PhaseSibling {
        public leafBias : int = 3000;
        public leafOwn : int = 3500;
        public PhaseLeaf() { self : PhaseMid& = this; phaseProbeMid(self, logLeafCtor); }
        ~PhaseLeaf() { self : PhaseMid& = this; phaseProbeMid(self, logLeafDtor); }
        public override tag(value : int) : int { return leafBias + value; }
        public override own(value : int) : int { return leafOwn + value; }
    }
    phaseRootProbe : PhaseRoot;
    phaseMidProbe : PhaseMid;
    phaseTagFn() : const Function& {
        return lookup(phaseRootProbe.getClass().getFunctions(), "tag");
    }
    phaseOwnFn() : const Function& {
        return lookup(phaseMidProbe.getClass().getFunctions(), "own");
    }
    phaseMidTagFn() : const Function& {
        return lookup(phaseMidProbe.getClass().getFunctions(), "tag");
    }
    phaseCall(function : const Function&, receiver : const Argument&, log : PhaseLog&) : int {
        value : int = 5; args : Argument[1]{Argument::capture(value)};
        report : rtti::InvocationValidation = function.validateOnArgs(receiver, args);
        if (!report.isValid()) {
            log.reason = (int) report.getReason();
            log.detail = (int) report.getDetail();
            return -3;
        }
        return function.invokeOnAs<int>(receiver, args);
    }
    phaseProbeRoot(self : PhaseRoot&, log : PhaseLog&) {
        log.tagOrdinary = self.tag(5);
        if (!phaseArmed) return;
        receiver : Argument = Argument::capture(self);
        log.tagReflected = phaseCall(phaseTagFn(), receiver, log);
    }
    phaseProbeMid(self : PhaseMid&, log : PhaseLog&) {
        rootView : PhaseRoot& = self;
        log.tagOrdinary = rootView.tag(5);
        log.midTagOrdinary = self.tag(5);
        log.ownOrdinary = self.own(5);
        if (!phaseArmed) return;
        receiver : Argument = Argument::capture(self);
        rootReceiver : Argument = Argument::capture(rootView);
        log.viewReflected = phaseCall(phaseTagFn(), rootReceiver, log);
        log.tagReflected = phaseCall(phaseTagFn(), receiver, log);
        log.midTagReflected = phaseCall(phaseMidTagFn(), receiver, log);
        log.ownReflected = phaseCall(phaseOwnFn(), receiver, log);
    }
    struct PlainRoot {
        public value : int = 4;
        public compute(input : int) : int { ++calls; marker = 9; return value + input + 50; }
    }
    struct PlainPadding { public padding : long = 17L; }
    struct PlainOffset : public PlainPadding, public PlainRoot {}
    struct PlainLeft : public PlainRoot {}
    struct PlainRight : public PlainRoot {}
    struct PlainRepeated : public PlainLeft, public PlainRight {}
    repeatedInput(value : const PlainRoot&) : int { ++calls; return value.value; }
    structProvider(self : PlainRoot&, value : int) : int -> PlainRoot::compute;
    class ProbeError : public FatalError { public ProbeError(code : int) : FatalError(code) {} }
    errorDrops : int = 0;
    class ProbeOwnedError : public FatalError {
        public ProbeOwnedError(code : int) : FatalError(code) {}
        public ~ProbeOwnedError() { ++errorDrops; }
    }
    struct Scope { ~Scope() { ++drops; } }
    throwing(value : int) : int { ++calls; guard : Scope; throw ProbeError(value); }
    trackedResult(value : int) : Tracked { ++calls; result : Tracked(value); return result; }
    wrapperResult(value : int) : Wrapper { ++calls; result : Wrapper(value); return result; }
    trackedThrowing(value : int) : Tracked { ++calls; throw ProbeError(value); }
    struct Boom {
        public id : int;
        Boom(value : int) : id(value) {}
        ~Boom() { ++drops; if (boomArmed) { boomArmed = false; throw ProbeError(id); } }
    }
    makeBoom(value : int) : Boom { result : Boom(value); return result; }
    ownedSeen : int = 0;
    ownedNulls : int = 0;
    struct OwnBase { public id : int = 1; ~OwnBase() { ++drops; lastDropped = id; } }
    struct OwnDerived : public OwnBase { public extra : int = 2; }
    struct OwnHolder { public inner : Tracked! = null; public tag : int = 6; }
    class OwnPrimary { public a : int = 11; public OwnPrimary() {} }
    class OwnSecondary { public b : int = 22; public OwnSecondary() {} }
    class OwnMulti : public OwnPrimary, public OwnSecondary {
        public OwnMulti() {}
        public ~OwnMulti() { ++drops; lastDropped = 900; }
    }
    struct ViewDeep { public deep : int = 33; }
    struct ViewPrimary { public a : int = 11; }
    struct ViewSecondary : public ViewDeep { public b : int = 22; }
    struct ViewMulti : public ViewPrimary, public ViewSecondary {
        public ViewMulti() {}
        public ~ViewMulti() { ++drops; lastDropped = 900; }
    }
    struct ViewZeroBase { public z : int = 44; }
    struct ViewZero : public ViewZeroBase {
        public ViewZero() {}
        public ~ViewZero() { ++drops; lastDropped = 901; }
    }
    struct ViewBoom : public ViewPrimary, public ViewSecondary {
        public ViewBoom() {}
        public ~ViewBoom() { ++drops; if (boomArmed) { boomArmed = false; throw ProbeError(88); } }
    }
    viewHeld : ViewSecondary!;
    viewBaseDrops : int = 0;
    consumeView(value : ViewSecondary!) {
        ++calls;
        if (value == null) ++ownedNulls; else ownedSeen = value.b;
    }
    consumeViewZero(value : ViewZeroBase!) { ++calls; ownedSeen = value.z; }
    consumeViewDeep(value : ViewDeep!) { ++calls; ownedSeen = value.deep; }
    consumeViewThrowing(value : ViewSecondary!) { ++calls; ownedSeen = value.b; throw ProbeError(65); }
    consumeViewBoom(value : ViewSecondary!) throws(ProbeError) { ++calls; boomArmed = true; }
    holdView(value : ViewSecondary!) { ++calls; viewHeld = value; }
    consumeSecondary(value : OwnSecondary!) {
        ++calls;
        if (value == null) ++ownedNulls; else ownedSeen = value->b;
    }
    typedef TrackedOwner : Tracked!;
    consumeAlias(value : TrackedOwner) { ++calls; ownedSeen = value.id; }
    consumeConstAlias(value : const TrackedOwner) { ++calls; ownedSeen = value.id; }
    consumeAliasThrowing(value : TrackedOwner) { ++calls; throw ProbeError(64); }
    swapA : Tracked!;
    swapB : Tracked!;
    consumeTracked(value : Tracked!) {
        ++calls;
        if (value == null) ++ownedNulls; else ownedSeen = value.id;
    }
    consumeThrowing(value : Tracked!) { ++calls; ownedSeen = value.id; throw ProbeError(63); }
    consumeBase(value : OwnBase!) { ++calls; ownedSeen = value.id; }
    consumeArray(value : int[]!) {
        ++calls;
        if (value == null) ++ownedNulls; else ownedSeen = (int) value.size;
    }
    ownerThenValue(value : Tracked!, other : int) { ++calls; }
    consumeTwiceTracked(first : Tracked!, second : Tracked!) { ++calls; }
    borrowThenTake(seen : const Tracked&, taken : Tracked!) : int {
        ++calls;
        id : int = seen.id;
        ownedSeen = taken.id;
        return id;
    }
    takeThenBorrow(taken : Tracked!, seen : const Tracked&) : int {
        ++calls;
        ownedSeen = taken.id;
        return seen.id;
    }
    drainTracked(value : Tracked#) { ++calls; ownedSeen = value.id; value.id = 5; }
    holderDrain(taken : Tracked!, holder : OwnHolder#) : int {
        ++calls;
        ownedSeen = taken.id;
        if (holder.inner != null) return -1;
        return holder.tag;
    }
    consumeConst(value : const Tracked!) { ++calls; ownedSeen = value.id; }
    consumeBoom(value : Boom!) throws(ProbeError) { ++calls; boomArmed = true; }
    drainBoth(first : Tracked#, second : Tracked#) : int {
        ++calls;
        first.id = first.id + 1;
        second.id = second.id + 10;
        return first.id;
    }
    pairTemporaries(left : const Tracked&, right : const Boom&) : int {
        ++calls; boomArmed = true; return left.id + right.id;
    }
    struct Hidden {
        public id : int;
        Hidden(value : int) : id(value) {}
        private ~Hidden() { ++drops; }
    }
    hiddenResult(value : int) : Hidden { ++calls; result : Hidden(value); return result; }
    ownedTrackedResult(value : int) : Tracked! { ++calls; return new Tracked(value); }
    nullTrackedResult() : Tracked! { ++calls; return null; }
    ownedAliasResult(value : int) : TrackedOwner {
        ++calls; result : TrackedOwner = new Tracked(value); return result;
    }
    ownedConstResult(value : int) : const Tracked! { ++calls; return new Tracked(value); }
    ownedThrowingResult(value : int) : Tracked! { ++calls; throw ProbeError(value); }
    ownedBoomResult(value : int) : Boom! { ++calls; return new Boom(value); }
    ownedResultNoCleanupAllocation(value : int) : Tracked! {
        ++calls;
        result : Tracked! = new Tracked(value);
        k_invocation_fail_allocation_after(0L);
        return result;
    }
    hiddenOwnerResult(value : int) : Hidden! { ++calls; return new Hidden(value); }
    ownedSecondaryResult() : OwnSecondary! {
        ++calls; result : OwnSecondary! = new OwnMulti(); return result;
    }
    ownedMultiResult() : OwnMulti! { ++calls; return new OwnMulti(); }
    struct LinkHolder {
        public next : Tracked*;
        LinkHolder(value : Tracked*) : next(value) {}
        ~LinkHolder() { ++drops; }
    }
    ownedLinkHolder(value : Tracked*) : LinkHolder! {
        ++calls; return new LinkHolder(value);
    }
    class OtherSecondary : public OwnSecondary {
        public OtherSecondary() {}
    }
    class ThrowingMulti : public OwnPrimary, public OwnSecondary {
        public ThrowingMulti() {}
        public ~ThrowingMulti() { ++drops; throw ProbeError(89); }
    }
    ownedClassThrowResult() : OwnSecondary! {
        ++calls; result : OwnSecondary! = new ThrowingMulti(); return result;
    }
    returnedView() : ViewSecondary! { ++calls; return viewHeld; }
    class OwnerResultObserver : public rtti::InvocationObserver {
        public mode : int = 0;
        public seen : bool = false;
        public nullSeen : bool = false;
        public held : Tracked! = null;
        public OwnerResultObserver() {}
        public override onVoid() {}
        public override onValue(argument : const Argument&) {
            seen = argument.canTakeOwner() && argument.isSlotWritable()
                && argument.canReadSlot() && argument.canMutate();
            nullSeen = argument.isNull();
            if (!nullSeen && argument.read<Tracked>().id != 81) seen = false;
            if (mode == 1 || mode == 3) {
                copy : Argument = argument;
                held = copy.takeOwner<Tracked>();
                if (!argument.isNull()) seen = false;
                again : Tracked! = argument.takeOwner<Tracked>();
                if (again != null) seen = false;
            }
            if (mode == 2 || mode == 3) throw ProbeError(95);
        }
    }
    class AliasResultObserver : public rtti::InvocationObserver {
        public held : TrackedOwner;
        public seen : bool = false;
        public AliasResultObserver() {}
        public override onVoid() {}
        public override onValue(argument : const Argument&) {
            try { wrong : Tracked! = argument.takeOwner<Tracked>(); return; }
            catch (error : ArgumentError&) {
                if (error.getReason() != ArgumentErrorReason::TYPE_MISMATCH) return;
            }
            held = argument.take<TrackedOwner>();
            seen = argument.isNull() && ((Tracked*) held) != null && held.id == 81;
        }
    }
    class ConstOwnerResultObserver : public rtti::InvocationObserver {
        public held : const Tracked! = null;
        public seen : bool = false;
        public ConstOwnerResultObserver() {}
        public override onVoid() {}
        public override onValue(argument : const Argument&) {
            if (argument.canMutate() || !argument.canTakeOwner() || !argument.isSlotWritable()) return;
            try { wrong : Tracked! = argument.takeOwner<Tracked>(); return; }
            catch (error : ArgumentError&) {
                if (error.getReason() != ArgumentErrorReason::CONST_VIOLATION) return;
            }
            held = argument.takeOwner<const Tracked>();
            seen = argument.isNull() && held != null && held.id == 81;
        }
    }
    class SecondaryResultObserver : public rtti::InvocationObserver {
        public held : OwnSecondary! = null;
        public take : bool = false;
        public seen : bool = false;
        public SecondaryResultObserver() {}
        public override onVoid() {}
        public override onValue(argument : const Argument&) {
            seen = argument.read<OwnSecondary>().b == 22 && argument.canTakeOwner();
            if (take) held = argument.takeOwner<OwnSecondary>();
        }
    }
    class TrackedObserver : public rtti::InvocationObserver {
        public seen : bool = false;
        public fail : bool = false;
        public dropsDuring : int = -1;
        public TrackedObserver() {}
        public override onVoid() { seen = false; }
        public override onValue(argument : const Argument&) {
            dropsDuring = drops;
            seen = argument.isBound() && argument.getLogicalType()->getKind() == rtti::TypeKind::STRUCT;
            if (fail) throw ProbeError(94);
        }
    }
    class Observer : public rtti::InvocationObserver {
        public value : int = 0;
        public fail : bool = false;
        public Observer() {}
        public override onVoid() { value = 42; }
        public override onValue(argument : const Argument&) {
            value = argument.read<int>();
            if (fail) throw ProbeError(93);
        }
    }
    class NullObserver : public rtti::InvocationObserver {
        public seen : bool = false;
        public NullObserver() {}
        public override onVoid() { seen = false; }
        public override onValue(argument : const Argument&) {
            seen = argument.isBound() && argument.isNull() && argument.get<int>() == null;
        }
    }
    class WideObserver : public rtti::InvocationObserver {
        public value : unsigned long long = 0uLL;
        public WideObserver() {}
        public override onVoid() { value = 0uLL; }
        public override onValue(argument : const Argument&) { value = argument.read<unsigned long long>(); }
    }
    class CallableObserver : public rtti::InvocationObserver {
        public seen : bool = false;
        public CallableObserver() {}
        public override onVoid() { seen = false; }
        public override onValue(argument : const Argument&) {
            seen = argument.isBound()
                && argument.getLogicalType()->getKind() == rtti::TypeKind::CALLABLE;
        }
    }
    testScalars() : int {
        b : bool = true; bArgs : Argument[1]{Argument::capture(b)};
        if (!find("boolIdentity").invokeAs<bool>(bArgs)) return 1;
        a : byte = (byte) -101; aArgs : Argument[1]{Argument::capture(a)};
        if (find("byteIdentity").invokeAs<byte>(aArgs) != a) return 2;
        ua : unsigned byte = (unsigned byte) 251; uaArgs : Argument[1]{Argument::capture(ua)};
        if (find("ubyteIdentity").invokeAs<unsigned byte>(uaArgs) != ua) return 3;
        s : short = (short) -31001; sArgs : Argument[1]{Argument::capture(s)};
        if (find("shortIdentity").invokeAs<short>(sArgs) != s) return 4;
        us : unsigned short = (unsigned short) 65001; usArgs : Argument[1]{Argument::capture(us)};
        if (find("ushortIdentity").invokeAs<unsigned short>(usArgs) != us) return 5;
        i : int = -2000000001; iArgs : Argument[1]{Argument::capture(i)};
        if (find("intIdentity").invokeAs<int>(iArgs) != i) return 6;
        ui : unsigned int = 4000000001u; uiArgs : Argument[1]{Argument::capture(ui)};
        if (find("uintIdentity").invokeAs<unsigned int>(uiArgs) != ui) return 7;
        l : long = -8000000000000000001L; lArgs : Argument[1]{Argument::capture(l)};
        if (find("longIdentity").invokeAs<long>(lArgs) != l) return 8;
        ul : unsigned long = 18000000000000000001uL; ulArgs : Argument[1]{Argument::capture(ul)};
        if (find("ulongIdentity").invokeAs<unsigned long>(ulArgs) != ul) return 9;
        ch : char = (char) 128578u; chArgs : Argument[1]{Argument::capture(ch)};
        if (find("charIdentity").invokeAs<char>(chArgs) != ch) return 10;
        f : float = 1.25f; fArgs : Argument[1]{Argument::capture(f)};
        if (find("floatIdentity").invokeAs<float>(fArgs) != f) return 11;
        d : double = -2.75; dArgs : Argument[1]{Argument::capture(d)};
        if (find("doubleIdentity").invokeAs<double>(dArgs) != d) return 12;
        color : Color = Color::BLUE; cArgs : Argument[1]{Argument::capture(color)};
        if (find("enumIdentity").invokeAs<Color>(cArgs) != color) return 13;
        strong : Strong = (Strong) 37; strongArgs : Argument[1]{Argument::capture(strong)};
        strongResult : Strong = find("strongIdentity").invokeAs<Strong>(strongArgs);
        if ((int) strongResult != (int) strong) return 14;
        staticFn : const Function& = lookup(service.getClass().getFunctions(), "staticValue");
        small : int = 3; smallArgs : Argument[1]{Argument::capture(small)};
        if (staticFn.invokeAs<int>(smallArgs) != 12) return 15;
        return 0;
    }
    testBindings() : int {
        value : int = 9; pointer : int* = &value; link : int+ = &value;
        reference : int& = value; view : int? = &value; owner : int! = new int(13);
        values : Argument[6]{Argument::capture(value), Argument::capture(pointer),
            Argument::capture(link), Argument::capture(reference), Argument::capture(view),
            Argument::capture(owner)};
        i : unsigned int = 0u;
        while (i < values.size) {
            args : Argument[1]{values[i]};
            expected : int = 9;
            if (i == 5u) expected = 13;
            if (find("readReference").invokeAs<int>(args) != expected) return (int) i + 1;
            ++i;
        }
        if (owner == null || *owner != 13) return 7;
        nullValue : const int* = null; nullArgs : Argument[1]{Argument::capture(nullValue)};
        if (find("readPointer").invokeAs<int>(nullArgs) != -1) return 8;
        linkArgs : Argument[1]{Argument::capture(link)};
        find("writeLink").invokeArgs(linkArgs);
        if (value != 71 || owner == null) return 9;
        return 0;
    }
    testArrays() : int {
        storage : int[3]{1, 2, 3};
        args : Argument[1]{Argument::capture(storage)};
        if (find("arrayLength").invokeAs<int>(args) != 3) return 1;
        empty : int&[0]{};
        emptyArgs : Argument[1]{Argument::capture(empty)};
        if (find("packed").invokeAs<int>(emptyArgs) != 0) return 2;
        return 0;
    }
    testArity() : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = find("defaulted").validateArgs(empty);
        if (report.getReason() != rtti::InvocationReason::ARGUMENT_COUNT
            || report.getIndex() != -1 || report.getExpectedCount() != 1u
            || report.getActualCount() != 0u || defaults != 0) return 1;
        value : int = 7; args : Argument[1]{Argument::capture(value)};
        if (find("defaulted").invokeAs<int>(args) != 7 || defaults != 0) return 2;
        extra : Argument[2]{args[0], args[0]};
        if (find("defaulted").validateArgs(extra).getReason()
            != rtti::InvocationReason::ARGUMENT_COUNT) return 3;
        if (find("zero").validateArgs(args).isValid()) return 4;
        if (find("packed").validateArgs(empty).getReason()
            != rtti::InvocationReason::ARGUMENT_COUNT) return 5;
        return 0;
    }
    testRejections() : int {
        before : int = calls;
        unbound : Argument; bad : Argument[1]{unbound};
        if (find("intIdentity").validateArgs(bad).getReason()
            != rtti::InvocationReason::UNBOUND_ARGUMENT) return 1;
        number : double = 1.0; wrong : Argument[1]{Argument::capture(number)};
        if (find("intIdentity").validateArgs(wrong).getIndex() != 0) return 2;
        constant : const int = 1; readonlyArgs : Argument[1]{Argument::capture(constant)};
        if (find("writeLink").validateArgs(readonlyArgs).getReason()
            != rtti::InvocationReason::CONST_VIOLATION) return 3;
        pointer : int* = null; nullArgs : Argument[1]{Argument::capture(pointer)};
        if (find("writeLink").validateArgs(nullArgs).getReason()
            != rtti::InvocationReason::NULL_NOT_ALLOWED) return 4;
        owner : int! = new int(19); holder : Argument = Argument::capture(owner);
        duplicate : Argument[2]{holder, holder};
        if (find("consumeTwice").validateArgs(duplicate).getReason()
            != rtti::InvocationReason::DUPLICATE_CONSUMPTION) return 5;
        wideValue : long long = (long long) 1;
        phased : Argument[3]{Argument::capture(wideValue), holder, holder};
        if (find("phaseThenDuplicates").validateArgs(phased).getReason()
            != rtti::InvocationReason::DUPLICATE_CONSUMPTION) return 15;
        borrowed : Argument[1]{Argument::borrow(owner)};
        if (find("consume").validateArgs(borrowed).getReason()
            != rtti::InvocationReason::OWNER_TAKE_FORBIDDEN) return 6;
        value : int = 2; args : Argument[1]{Argument::capture(value)};
        if (find("drainValue").validateArgs(args).getReason()
            != rtti::InvocationReason::DRAIN_FORBIDDEN) return 7;
        receiver : Argument = Argument::capture(service);
        if (find("intIdentity").validateOnArgs(receiver, args).getReason()
            != rtti::InvocationReason::RECEIVER_MISMATCH) return 8;
        try { find("intIdentity").invokeAs<unsigned int>(args); return 9; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::RESULT_TYPE_MISMATCH
                || error.getIndex() != -3) return 10;
        }
        if (owner == null || *owner != 19 || calls != before) return 11;
        strong : Strong = (Strong) 1; strongArgs : Argument[1]{Argument::capture(strong)};
        try { find("strongIdentity").invokeAs<OtherStrong>(strongArgs); return 12; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::RESULT_TYPE_MISMATCH) return 13;
        }
        if (calls != before) return 14;
        return 0;
    }
    testRedirects() : int {
        value : int = 3; args : Argument[1]{Argument::capture(value)};
        receiver : Argument = Argument::capture(service);
        direct : const Function& = lookup(service.getClass().getFunctions(), "forwarded");
        if (direct.invokeOnAs<int>(receiver, args) != 123 || marker != 2) return 1;
        nonvirtual : const Function& = lookup(service.getClass().getFunctions(), "nonvirtual");
        if (nonvirtual.invokeOnAs<int>(receiver, args) != 223 || marker != 7) return 3;
        serviceReference : Service& = service;
        freeArgs : Argument[2]{Argument::capture(serviceReference), Argument::capture(value)};
        if (find("memberProvider").invokeAs<int>(freeArgs) != 23 || marker != 1) return 2;
        plain : PlainOffset;
        plainReference : PlainOffset& = plain;
        plainArgs : Argument[2]{Argument::capture(plainReference), Argument::capture(value)};
        if (find("structProvider").invokeAs<int>(plainArgs) != 57 || marker != 9) return 4;
        return 0;
    }
    testVirtual() : int {
        value : int = 7; args : Argument[1]{Argument::capture(value)};
        base : Service& = derived; receiver : Argument = Argument::capture(base);
        declaration : const Function& = lookup(service.getClass().getFunctions(), "compute");
        if (declaration.invokeOnAs<int>(receiver, args) != 507 || marker != 3) return 1;
        complete : Argument = Argument::capture(derived);
        if (declaration.invokeOnAs<int>(complete, args) != 507 || marker != 3) return 2;
        abstractView : Abstract& = concrete;
        abstractReceiver : Argument = Argument::capture(abstractView);
        concreteMethods : const Function?[]? = concrete.getClass().getFunctions();
        selected : const Function& = lookup(concreteMethods, "score");
        actualReceiver : Argument = Argument::capture(concrete);
        if (selected.invokeOnAs<int>(actualReceiver, args) != 607 || marker != 4) return 3;
        interfaceView : Scored& = scored;
        interfaceReceiver : Argument = Argument::capture(interfaceView);
        bases : const TypeInfo?[]? = scored.getClass().getBases();
        if (bases == null) return 4;
        i : unsigned int = 0u;
        while (i < bases->size) {
            if (String(bases[i]->getName()) == String("Scored")) {
                interfaceType : const Interface? = (const Interface?) bases[i];
                if (interfaceType == null) return 5;
                method : const Function& = lookup(interfaceType->getFunctions(), "score");
                if (method.invokeOnAs<int>(interfaceReceiver, args) != 907 || marker != 8) return 6;
                return 0;
            }
            ++i;
        }
        return 7;
    }
    abstractDeclaration(function : const Function&) : int {
        value : int = 8; args : Argument[1]{Argument::capture(value)};
        reference : Abstract& = concrete;
        receiver : Argument = Argument::capture(reference);
        return function.invokeOnAs<int>(receiver, args);
    }
    testDiamonds() : int {
        value : int = 5; args : Argument[1]{Argument::capture(value)};
        rootObject : Root;
        declaration : const Function& = lookup(rootObject.getClass().getFunctions(), "score");
        root : Root& = diamond; receiver : Argument = Argument::capture(root);
        if (declaration.invokeOnAs<int>(receiver, args) != 805 || marker != 6) return 1;
        left : Left& = repeated; leftRoot : Root& = left;
        right : Right& = repeated; rightRoot : Root& = right;
        leftReceiver : Argument = Argument::capture(leftRoot);
        rightReceiver : Argument = Argument::capture(rightRoot);
        if (declaration.invokeOnAs<int>(leftReceiver, args) != 705) return 2;
        if (declaration.invokeOnAs<int>(rightReceiver, args) != 705) return 3;
        complete : Argument = Argument::capture(repeated);
        if (declaration.invokeOnAs<int>(complete, args) != 705) return 4;
        plain : PlainRepeated;
        ambiguous : Argument[1]{Argument::capture(plain)};
        if (find("repeatedInput").validateArgs(ambiguous).getReason()
            != rtti::InvocationReason::TYPE_MISMATCH) return 5;
        guardedReceiver : Argument = Argument::capture(guarded);
        if (declaration.validateOnArgs(guardedReceiver, args).getReason()
            != rtti::InvocationReason::RECEIVER_MISMATCH) return 6;
        return 0;
    }
    testResults() : int {
        empty : Argument[0]{};
        observer : Observer;
        find("zero").invokeWithResultArgs(observer, empty);
        if (observer.value != 42) return 1;
        pointer : int* = find("nullPointer").invokeAs<int*>(empty);
        if (pointer != null) return 2;
        nullObserver : NullObserver;
        find("nullPointer").invokeWithResultArgs(nullObserver, empty);
        if (!nullObserver.seen) return 7;
        value : int = 4; args : Argument[1]{Argument::capture(value)};
        find("intIdentity").invokeWithResultArgs(observer, args);
        if (observer.value != 4) return 3;
        pair : Pair = find("pairResult").invokeAs<Pair>(args);
        if (pair.first != 1004L || pair.second != 6) return 4;
        receiver : Argument = Argument::capture(service);
        member : const Function& = lookup(service.getClass().getFunctions(), "makePair");
        memberPair : Pair = member.invokeOnAs<Pair>(receiver, args);
        if (memberPair.first != 20L || memberPair.second != 4) return 5;
        find("pairResult").invokeArgs(args);
        descriptorEvaluations = 0;
        arrayEvaluations = 0;
        if (countedDescriptor().invokeAs<int>(countedArray(args)) != 4
            || descriptorEvaluations != 1 || arrayEvaluations != 1) return 6;
        return 0;
    }
    testThrows() : int {
        drops = 0;
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        try {
            scope : Scope;
            find("throwing").invokeAs<int>(args);
            return 1;
        } catch (error : ProbeError&) { if (error.getCode() != 81) return 2; }
        if (drops != 2) return 3;
        try {
            try { find("throwing").invokeArgs(args); }
            catch (error : ProbeError&) { throw; }
        } catch (error : FatalError&) { if (error.getCode() != 81) return 4; }
        try {
            try { find("throwing").invokeAs<int>(args); }
            catch (outer : ProbeError&) {
                try { throw ProbeError(97); }
                catch (inner : FatalError&) { if (inner.getCode() != 97) return 9; }
                throw;
            }
        } catch (original : ProbeError&) { if (original.getCode() != 81) return 10; }
        observer : Observer;
        observer.fail = true;
        try { find("intIdentity").invokeWithResultArgs(observer, args); return 5; }
        catch (error : ProbeError&) { if (error.getCode() != 93) return 6; }
        if (k_invocation_live_frames() != 0uL) return 7;
        if (find("intIdentity").invokeAs<int>(args) != 81) return 8;
        return 0;
    }
    testOwnerConsume() : int {
        before : int = calls; dropsBefore : int = drops;
        owner : Tracked! = new Tracked(21);
        args : Argument[1]{Argument::capture(owner)};
        if (!find("consumeTracked").validateArgs(args).isValid()) return 1;
        if (owner == null || calls != before || drops != dropsBefore) return 2;
        find("consumeTracked").invokeArgs(args);
        if (owner != null || calls != before + 1 || ownedSeen != 21) return 3;
        if (drops != dropsBefore + 1 || lastDropped != 21) return 4;
        if (k_invocation_live_frames() != 0uL) return 5;
        empty : Tracked! = null;
        nullArgs : Argument[1]{Argument::capture(empty)};
        nulls : int = ownedNulls;
        find("consumeTracked").invokeArgs(nullArgs);
        if (ownedNulls != nulls + 1 || drops != dropsBefore + 1) return 6;
        derived : OwnDerived! = new OwnDerived();
        derivedArgs : Argument[1]{Argument::capture(derived)};
        find("consumeBase").invokeArgs(derivedArgs);
        if (derived != null || ownedSeen != 1 || drops != dropsBefore + 2 || lastDropped != 1) return 7;
        scalar : int! = new int(4);
        scalarArgs : Argument[1]{Argument::capture(scalar)};
        find("consume").invokeArgs(scalarArgs);
        if (scalar != null) return 8;
        return 0;
    }
    testOwnerInteriorBase() : int {
        before : int = calls; dropsBefore : int = drops; nulls : int = ownedNulls;
        ordinary : OwnMulti! = new OwnMulti();
        ordinaryTarget : OwnSecondary! = ordinary;
        if (ordinary != null || ordinaryTarget == null) return 1;
        consumeSecondary(ordinaryTarget);
        if (ordinaryTarget != null || ownedSeen != 22 || calls != before + 1) return 2;
        if (drops != dropsBefore + 1 || lastDropped != 900) return 3;
        reflected : OwnMulti! = new OwnMulti();
        args : Argument[1]{Argument::capture(reflected)};
        if (!find("consumeSecondary").validateArgs(args).isValid()) return 4;
        ownedSeen = 0;
        find("consumeSecondary").invokeArgs(args);
        if (reflected != null || ownedSeen != 22 || calls != before + 2) return 5;
        if (drops != dropsBefore + 2 || lastDropped != 900) return 6;
        empty : OwnMulti!;
        emptyArgs : Argument[1]{Argument::capture(empty)};
        find("consumeSecondary").invokeArgs(emptyArgs);
        if (ownedNulls != nulls + 1 || drops != dropsBefore + 2) return 7;
        if (k_invocation_live_frames() != 0uL) return 8;
        return 0;
    }
    testViewProjection() : int {
        before : int = calls; dropsBefore : int = drops; nulls : int = ownedNulls;
        if (k_invocation_view_records() != 0uL || k_invocation_view_mask() != 0uL) return 1;
        multi : ViewMulti! = new ViewMulti();
        args : Argument[1]{Argument::capture(multi)};
        if (!find("consumeView").validateArgs(args).isValid()) return 2;
        if (multi == null || k_invocation_view_records() != 0uL || k_invocation_live_frames() != 0uL) return 3;
        ownedSeen = 0;
        find("consumeView").invokeArgs(args);
        if (multi != null || ownedSeen != 22 || calls != before + 1) return 4;
        if (drops != dropsBefore + 1 || lastDropped != 900) return 5;
        if (k_invocation_view_records() != 0uL || k_invocation_view_mask() != 0uL) return 6;
        if (k_invocation_live_frames() != 0uL) return 7;
        zero : ViewZero! = new ViewZero();
        zeroArgs : Argument[1]{Argument::capture(zero)};
        ownedSeen = 0;
        find("consumeViewZero").invokeArgs(zeroArgs);
        if (zero != null || ownedSeen != 44 || drops != dropsBefore + 2 || lastDropped != 901) return 8;
        if (k_invocation_view_records() != 0uL || k_invocation_live_frames() != 0uL) return 9;
        empty : ViewMulti!;
        emptyArgs : Argument[1]{Argument::capture(empty)};
        find("consumeView").invokeArgs(emptyArgs);
        if (ownedNulls != nulls + 1 || drops != dropsBefore + 2 || k_invocation_view_records() != 0uL) return 10;
        same : ViewSecondary! = new ViewSecondary();
        sameArgs : Argument[1]{Argument::capture(same)};
        find("consumeView").invokeArgs(sameArgs);
        if (same != null || k_invocation_view_records() != 0uL || drops != dropsBefore + 2) return 11;
        return 0;
    }
    testViewThrow() : int {
        before : int = calls; dropsBefore : int = drops;
        multi : ViewMulti! = new ViewMulti();
        args : Argument[1]{Argument::capture(multi)};
        try { find("consumeViewThrowing").invokeArgs(args); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 65) return 2; }
        if (multi != null || calls != before + 1 || ownedSeen != 22) return 3;
        if (drops != dropsBefore + 1 || lastDropped != 900) return 4;
        if (k_invocation_view_records() != 0uL || k_invocation_live_frames() != 0uL) return 5;
        boom : ViewBoom! = new ViewBoom();
        boomArgs : Argument[1]{Argument::capture(boom)};
        try { find("consumeViewBoom").invokeArgs(boomArgs); return 6; }
        catch (error : ProbeError&) { if (error.getCode() != 88) return 7; }
        if (boom != null || calls != before + 2 || drops != dropsBefore + 2 || boomArmed) return 8;
        if (k_invocation_view_records() != 0uL || k_invocation_live_frames() != 0uL) return 9;
        return 0;
    }
    testViewEscape() : int {
        before : int = calls; dropsBefore : int = drops;
        multi : ViewMulti! = new ViewMulti();
        args : Argument[1]{Argument::capture(multi)};
        find("holdView").invokeArgs(args);
        if (multi != null || viewHeld == null || calls != before + 1) return 1;
        if (drops != dropsBefore || k_invocation_view_records() != 1uL || k_invocation_view_mask() == 0uL) return 2;
        viewHeld = null;
        if (drops != dropsBefore + 1 || lastDropped != 900) return 3;
        if (k_invocation_view_records() != 0uL || k_invocation_view_mask() != 0uL) return 4;
        if (k_invocation_live_frames() != 0uL) return 5;
        return 0;
    }
    stageEscaped() : int {
        viewBaseDrops = drops;
        multi : ViewMulti! = new ViewMulti();
        args : Argument[1]{Argument::capture(multi)};
        find("holdView").invokeArgs(args);
        if (multi != null || viewHeld == null) return 1;
        if (drops != viewBaseDrops || k_invocation_view_records() != 1uL) return 2;
        return 0;
    }
    releaseEscaped() : int { viewHeld = null; return 0; }
    verifyEscaped() : int {
        if (viewHeld != null) return 1;
        if (drops != viewBaseDrops + 1 || lastDropped != 900) return 2;
        if (k_invocation_view_records() != 0uL || k_invocation_view_mask() != 0uL) return 3;
        if (k_invocation_live_frames() != 0uL) return 4;
        return 0;
    }
    testViewChain() : int {
        before : int = calls; dropsBefore : int = drops;
        multi : ViewMulti! = new ViewMulti();
        args : Argument[1]{Argument::capture(multi)};
        find("holdView").invokeArgs(args);
        if (k_invocation_view_records() != 1uL || viewHeld == null) return 1;
        chained : Argument[1]{Argument::capture(viewHeld)};
        ownedSeen = 0;
        find("consumeViewDeep").invokeArgs(chained);
        if (viewHeld != null || ownedSeen != 33 || calls != before + 2) return 2;
        if (drops != dropsBefore + 1 || lastDropped != 900) return 3;
        if (k_invocation_view_records() != 0uL || k_invocation_view_mask() != 0uL) return 4;
        if (k_invocation_live_frames() != 0uL) return 5;
        return 0;
    }
    viewSweep() : int {
        refused : int = 0; n : long = 0L;
        while (n < 24L) {
            multi : ViewMulti! = new ViewMulti();
            args : Argument[1]{Argument::capture(multi)};
            callsBefore : int = calls; dropsBefore : int = drops;
            failed : bool = false;
            k_invocation_fail_allocation_after(n);
            try { find("consumeView").invokeArgs(args); }
            catch (error : rtti::InvocationError&) {
                k_invocation_fail_allocation_after(-1L);
                if (error.getReason() != rtti::InvocationReason::ALLOCATION_FAILED) return 1;
                failed = true;
            }
            k_invocation_fail_allocation_after(-1L);
            if (k_invocation_live_frames() != 0uL || k_invocation_view_records() != 0uL) return 2;
            if (k_invocation_view_mask() != 0uL) return 3;
            if (failed) {
                if (multi == null || calls != callsBefore || drops != dropsBefore) return 4;
                ++refused;
            } else {
                if (multi != null || calls != callsBefore + 1 || drops != dropsBefore + 1) return 5;
                break;
            }
            ++n;
        }
        if (n >= 24L) return 6;
        return refused >= 3 ? 0 : 7;
    }
    testAliasOwners() : int {
        before : int = calls; dropsBefore : int = drops;
        owner : TrackedOwner = new Tracked(81);
        args : Argument[1]{Argument::capture(owner)};
        if (!find("consumeAlias").validateArgs(args).isValid()) return 1;
        find("consumeAlias").invokeArgs(args);
        if ((Tracked*) owner != null || ownedSeen != 81 || calls != before + 1 || drops != dropsBefore + 1) return 2;
        other : TrackedOwner = new Tracked(82);
        otherArgs : Argument[1]{Argument::capture(other)};
        if (!find("consumeConstAlias").validateArgs(otherArgs).isValid()) return 3;
        find("consumeConstAlias").invokeArgs(otherArgs);
        if ((Tracked*) other != null || ownedSeen != 82 || calls != before + 2 || drops != dropsBefore + 2) return 4;
        failing : TrackedOwner = new Tracked(83);
        failingArgs : Argument[1]{Argument::capture(failing)};
        try { find("consumeAliasThrowing").invokeArgs(failingArgs); return 5; }
        catch (error : ProbeError&) { if (error.getCode() != 64) return 6; }
        if ((Tracked*) failing != null || calls != before + 3 || drops != dropsBefore + 3 || lastDropped != 83) return 7;
        if (k_invocation_live_frames() != 0uL) return 8;
        return 0;
    }
    testOwnerThrow() : int {
        before : int = calls; dropsBefore : int = drops;
        owner : Tracked! = new Tracked(22);
        args : Argument[1]{Argument::capture(owner)};
        try { find("consumeThrowing").invokeArgs(args); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 63) return 2; }
        if (owner != null) return 3;
        if (calls != before + 1 || ownedSeen != 22) return 4;
        if (drops != dropsBefore + 1 || lastDropped != 22) return 5;
        if (k_invocation_live_frames() != 0uL) return 6;
        return 0;
    }
    testOwnerPreflight() : int {
        before : int = calls; dropsBefore : int = drops;
        owner : Tracked! = new Tracked(23);
        number : double = 1.5;
        wrong : Argument[2]{Argument::capture(owner), Argument::capture(number)};
        if (find("ownerThenValue").validateArgs(wrong).getIndex() != 1) return 1;
        try { find("ownerThenValue").invokeArgs(wrong); return 2; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::TYPE_MISMATCH || error.getIndex() != 1) return 3;
        }
        borrowed : Argument[1]{Argument::borrow(owner)};
        if (find("consumeTracked").validateArgs(borrowed).getReason()
            != rtti::InvocationReason::OWNER_TAKE_FORBIDDEN) return 4;
        plain : int = 1;
        plainArgs : Argument[1]{Argument::capture(plain)};
        if (find("consumeTracked").validateArgs(plainArgs).getReason()
            != rtti::InvocationReason::OWNER_TAKE_FORBIDDEN) return 5;
        constOwner : const Tracked! = new Tracked(24);
        constArgs : Argument[1]{Argument::capture(constOwner)};
        if (find("consumeTracked").validateArgs(constArgs).getReason()
            != rtti::InvocationReason::CONST_VIOLATION) return 6;
        unrelated : OwnBase! = new OwnBase();
        unrelatedArgs : Argument[1]{Argument::capture(unrelated)};
        if (find("consumeTracked").validateArgs(unrelatedArgs).getReason()
            != rtti::InvocationReason::TYPE_MISMATCH) return 7;
        counts : long[]! = new long[3];
        countArgs : Argument[1]{Argument::capture(counts)};
        report : rtti::InvocationValidation = find("consumeArray").validateArgs(countArgs);
        if (report.getReason() != rtti::InvocationReason::TYPE_MISMATCH
            || report.getDetail() != rtti::InvocationDetail::INCOMPLETE_S4_CONVERSION) return 8;
        try { find("consumeArray").invokeArgs(countArgs); return 9; }
        catch (error : rtti::InvocationError&) { }
        if (owner == null || owner.id != 23 || constOwner == null || unrelated == null || counts == null) return 10;
        if (calls != before || drops != dropsBefore || k_invocation_live_frames() != 0uL) return 11;
        return 0;
    }
    testOwnerAliases() : int {
        before : int = calls; dropsBefore : int = drops;
        owner : Tracked! = new Tracked(25);
        holder : Argument = Argument::capture(owner);
        twice : Argument[2]{holder, holder};
        report : rtti::InvocationValidation = find("consumeTwiceTracked").validateArgs(twice);
        if (report.getReason() != rtti::InvocationReason::DUPLICATE_CONSUMPTION || report.getIndex() != 1) return 1;
        try { find("consumeTwiceTracked").invokeArgs(twice); return 2; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::DUPLICATE_CONSUMPTION) return 3;
        }
        if (owner == null || owner.id != 25 || calls != before || drops != dropsBefore) return 4;
        mixed : Argument[2]{Argument::borrow(owner), Argument::capture(owner)};
        if (find("borrowThenTake").invokeAs<int>(mixed) != 25) return 5;
        if (owner != null || ownedSeen != 25 || drops != dropsBefore + 1 || lastDropped != 25) return 6;
        reverse : Tracked! = new Tracked(26);
        reverseArgs : Argument[2]{Argument::capture(reverse), Argument::borrow(reverse)};
        if (find("takeThenBorrow").invokeAs<int>(reverseArgs) != 26) return 7;
        if (reverse != null || ownedSeen != 26 || drops != dropsBefore + 2 || lastDropped != 26) return 8;
        if (k_invocation_live_frames() != 0uL) return 9;
        return 0;
    }
    testDrain() : int {
        before : int = calls; dropsBefore : int = drops;
        source : Tracked(41);
        args : Argument[1]{Argument::capture(#source)};
        if (!find("drainTracked").validateArgs(args).isValid()) return 1;
        find("drainTracked").invokeArgs(args);
        if (source.id != 5 || ownedSeen != 41 || calls != before + 1 || drops != dropsBefore) return 2;
        named : Tracked# = #source;
        namedArgs : Argument[1]{Argument::capture(named)};
        find("drainTracked").invokeArgs(namedArgs);
        if (ownedSeen != 5 || drops != dropsBefore) return 3;
        owner : Tracked! = new Tracked(42);
        ownerArgs : Argument[1]{Argument::capture(owner)};
        if (find("drainTracked").validateArgs(ownerArgs).getReason()
            != rtti::InvocationReason::DRAIN_FORBIDDEN) return 4;
        plain : Tracked(43);
        plainArgs : Argument[1]{Argument::capture(plain)};
        if (find("drainTracked").validateArgs(plainArgs).getReason()
            != rtti::InvocationReason::DRAIN_FORBIDDEN) return 5;
        other : OwnBase;
        otherArgs : Argument[1]{Argument::capture(#other)};
        if (find("drainTracked").validateArgs(otherArgs).getReason()
            != rtti::InvocationReason::TYPE_MISMATCH) return 6;
        if (owner == null || owner.id != 42 || calls != before + 2) return 7;
        return 0;
    }
    testOwnerInDrained() : int {
        before : int = calls; dropsBefore : int = drops;
        ordinary : OwnHolder;
        ordinary.inner = new Tracked(30);
        if (holderDrain(ordinary.inner, #ordinary) != 6) return 1;
        if (ordinary.inner != null || ownedSeen != 30 || drops != dropsBefore + 1) return 2;
        holder : OwnHolder;
        holder.inner = new Tracked(31);
        args : Argument[2]{Argument::capture(holder.inner), Argument::capture(#holder)};
        if (!find("holderDrain").validateArgs(args).isValid()) return 3;
        if (find("holderDrain").invokeAs<int>(args) != 6) return 4;
        if (holder.inner != null || ownedSeen != 31 || calls != before + 2) return 5;
        if (drops != dropsBefore + 2 || lastDropped != 31) return 6;
        return 0;
    }
    testSharedDrain() : int {
        before : int = calls;
        ordinary : Tracked(3);
        if (drainBoth(#ordinary, #ordinary) != 14 || ordinary.id != 14) return 1;
        reflected : Tracked(3);
        args : Argument[2]{Argument::capture(#reflected), Argument::capture(#reflected)};
        if (!find("drainBoth").validateArgs(args).isValid()) return 2;
        if (find("drainBoth").invokeAs<int>(args) != 14) return 3;
        if (reflected.id != ordinary.id || calls != before + 2) return 4;
        if (k_invocation_live_frames() != 0uL) return 5;
        return 0;
    }
    testArrayOwner() : int {
        before : int = calls;
        counts : int[]! = new int[3];
        args : Argument[1]{Argument::capture(counts)};
        if (!find("consumeArray").validateArgs(args).isValid()) return 1;
        find("consumeArray").invokeArgs(args);
        if (counts != null || ownedSeen != 3 || calls != before + 1) return 2;
        empty : int[]! = null;
        emptyArgs : Argument[1]{Argument::capture(empty)};
        nulls : int = ownedNulls;
        find("consumeArray").invokeArgs(emptyArgs);
        if (ownedNulls != nulls + 1 || ownedSeen != 3 || calls != before + 2) return 3;
        if (k_invocation_live_frames() != 0uL) return 4;
        return 0;
    }
    testConstReferentOwner() : int {
        before : int = calls; dropsBefore : int = drops;
        owner : Tracked! = new Tracked(27);
        args : Argument[1]{Argument::capture(owner)};
        if (!find("consumeConst").validateArgs(args).isValid()) return 1;
        find("consumeConst").invokeArgs(args);
        if (owner != null || ownedSeen != 27 || calls != before + 1) return 2;
        if (drops != dropsBefore + 1 || lastDropped != 27) return 3;
        return 0;
    }
    testOwnerDestructorThrow() : int {
        before : int = calls; dropsBefore : int = drops;
        ordinary : Boom! = new Boom(78);
        try { consumeBoom(ordinary); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 78) return 2; }
        if (ordinary != null || drops != dropsBefore + 1 || boomArmed) return 3;
        owner : Boom! = new Boom(79);
        args : Argument[1]{Argument::capture(owner)};
        try { find("consumeBoom").invokeArgs(args); return 4; }
        catch (error : ProbeError&) { if (error.getCode() != 79) return 5; }
        if (owner != null || calls != before + 2 || drops != dropsBefore + 2 || boomArmed) return 6;
        if (k_invocation_live_frames() != 0uL) return 7;
        return 0;
    }
    ownerSweep() : int {
        refused : int = 0; n : long = 0L;
        while (n < 16L) {
            owner : Tracked! = new Tracked(71);
            args : Argument[1]{Argument::capture(owner)};
            callsBefore : int = calls; dropsBefore : int = drops;
            failed : bool = false;
            k_invocation_fail_allocation_after(n);
            try { find("consumeTracked").invokeArgs(args); }
            catch (error : rtti::InvocationError&) {
                k_invocation_fail_allocation_after(-1L);
                if (error.getReason() != rtti::InvocationReason::ALLOCATION_FAILED) return 1;
                failed = true;
            }
            k_invocation_fail_allocation_after(-1L);
            if (k_invocation_live_frames() != 0uL) return 2;
            if (failed) {
                if (owner == null || calls != callsBefore || drops != dropsBefore) return 3;
                ++refused;
            } else {
                if (owner != null || calls != callsBefore + 1 || drops != dropsBefore + 1) return 4;
                break;
            }
            ++n;
        }
        if (n >= 16L) return 5;
        return refused >= 2 ? 0 : 6;
    }
    testSwapRefused() : int {
        before : int = calls; dropsBefore : int = drops;
        swapA = new Tracked(51);
        swapB = new Tracked(52);
        args : Argument[2]{Argument::capture(swapA), Argument::capture(swapB)};
        if (!find("consumeTwiceTracked").validateArgs(args).isValid()) return 1;
        k_invocation_swap_before_commit(1);
        try { find("consumeTwiceTracked").invokeArgs(args); return 2; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::SOURCE_CHANGED || error.getIndex() != 0) return 3;
        }
        k_invocation_swap_before_commit(0);
        if (swapA == null || swapA.id != 52 || swapB == null || swapB.id != 51) return 4;
        if (calls != before || drops != dropsBefore || k_invocation_live_frames() != 0uL) return 5;
        swapA = null;
        swapB = null;
        if (drops != dropsBefore + 2) return 6;
        return 0;
    }
    testPhases() : int {
        before : int = calls;
        empty : Argument[0]{};
        if (!find("wideResult").validateArgs(empty).isValid()) return 1;
        if (!find("ownerResult").validateArgs(empty).isValid()) return 2;
        if (!find("nontrivialResult").validateArgs(empty).isValid()) return 3;
        if (!find("arrayResult").validateArgs(empty).isValid()) return 7;
        if (find("callableResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_CALLABLE_RESULT) return 8;
        pair : Pair(1L, 2); aggregateArgs : Argument[1]{Argument::capture(pair)};
        if (find("aggregateInput").validateArgs(aggregateArgs).getDetail()
            != rtti::InvocationDetail::DEFERRED_BY_VALUE_AGGREGATE_INPUT) return 4;
        owner : int! = new int(4); ownerArgs : Argument[1]{Argument::capture(owner)};
        if (!find("consume").validateArgs(ownerArgs).isValid()) return 5;
        if (calls != before || owner == null) return 6;
        return 0;
    }
    testWide() : int {
        index : int = 0;
        while (index < 4) {
            w : unsigned long long = wideValue(index);
            other : unsigned long long = wideValue(3 - index);
            s : long long = (long long) w;
            a : long = 11L; b : long = 22L; c : long = 33L; d : long = 44L; e : long = 55L; f : long = 66L;
            t : int = 12345 + index; x : double = 1.5;
            a0 : Argument[2]{Argument::capture(w), Argument::capture(t)};
            if (find("wlane0").invokeAs<unsigned long>(a0) != wlane0(w, t)) return 1;
            a4 : Argument[6]{Argument::capture(a), Argument::capture(b), Argument::capture(c),
                             Argument::capture(d), Argument::capture(w), Argument::capture(t)};
            if (find("wlane4").invokeAs<unsigned long>(a4) != wlane4(a, b, c, d, w, t)) return 2;
            a5 : Argument[7]{Argument::capture(a), Argument::capture(b), Argument::capture(c),
                             Argument::capture(d), Argument::capture(e), Argument::capture(w),
                             Argument::capture(t)};
            if (find("wlane5").invokeAs<unsigned long>(a5) != wlane5(a, b, c, d, e, w, t)) return 3;
            s5 : Argument[7]{Argument::capture(a), Argument::capture(b), Argument::capture(c),
                             Argument::capture(d), Argument::capture(e), Argument::capture(s),
                             Argument::capture(t)};
            if (find("wlaneSigned5").invokeAs<unsigned long>(s5) != wlaneSigned5(a, b, c, d, e, s, t))
                return 4;
            a6 : Argument[8]{Argument::capture(a), Argument::capture(b), Argument::capture(c),
                             Argument::capture(d), Argument::capture(e), Argument::capture(f),
                             Argument::capture(w), Argument::capture(t)};
            if (find("wlane6").invokeAs<unsigned long>(a6) != wlane6(a, b, c, d, e, f, w, t)) return 5;
            two : Argument[6]{Argument::capture(a), Argument::capture(b), Argument::capture(c),
                              Argument::capture(w), Argument::capture(other), Argument::capture(t)};
            if (find("wlaneTwo").invokeAs<unsigned long>(two) != wlaneTwo(a, b, c, w, other, t))
                return 6;
            sse : Argument[8]{Argument::capture(x), Argument::capture(a), Argument::capture(b),
                              Argument::capture(c), Argument::capture(d), Argument::capture(e),
                              Argument::capture(w), Argument::capture(t)};
            if (find("wlaneSse").invokeAs<unsigned long>(sse) != wlaneSse(x, a, b, c, d, e, w, t))
                return 7;
            pair : Pair = find("wlaneSret").invokeAs<Pair>(a4);
            ordinaryPair : Pair = wlaneSret(a, b, c, d, w, t);
            if (pair.first != ordinaryPair.first || pair.second != ordinaryPair.second) return 8;
            receiver : Argument = Argument::capture(service);
            member : const Function& = lookup(service.getClass().getFunctions(), "wlaneMember");
            mArgs : Argument[6]{Argument::capture(a), Argument::capture(b), Argument::capture(c),
                                Argument::capture(d), Argument::capture(w), Argument::capture(t)};
            if (member.invokeOnAs<unsigned long>(receiver, mArgs) != service.wlaneMember(a, b, c, d, w, t))
                return 9;
            echo : Argument[2]{Argument::capture(a), Argument::capture(w)};
            if (find("wideEcho").invokeAs<unsigned long long>(echo) != wideEcho(a, w)) return 10;
            negate : Argument[1]{Argument::capture(s)};
            if (find("wideNegate").invokeAs<long long>(negate) != wideNegate(s)) return 11;
            observer : WideObserver;
            find("wideEcho").invokeWithResultArgs(observer, echo);
            if (observer.value != wideEcho(a, w)) return 12;
            find("wideEcho").invokeArgs(echo);
            unsignedValue : unsigned long long = w; bad : Argument[1]{Argument::capture(unsignedValue)};
            if (find("wideNegate").validateArgs(bad).getDetail()
                != rtti::InvocationDetail::INCOMPLETE_S4_CONVERSION) return 13;
            ++index;
        }
        if (k_invocation_live_frames() != 0uL) return 14;
        return 0;
    }
    testCallables() : int {
        empty : Argument[0]{};
        before : int = calls;
        freeResult : Fn = find("freeCallable").invokeAs<Fn>(empty);
        if (freeResult == null || freeResult(4) != 7) return 1;
        bound : Fn = find("boundCallable").invokeAs<Fn>(empty);
        ordinary : Fn = service.compute;
        if (bound == null || bound(3) != ordinary(3)) return 2;
        absent : Fn = find("nullCallable").invokeAs<Fn>(empty);
        if (absent != null) return 3;
        observer : CallableObserver;
        find("boundCallable").invokeWithResultArgs(observer, empty);
        if (!observer.seen) return 4;
        find("freeCallable").invokeArgs(empty);
        if (calls - before != 8) return 5;
        try { find("freeCallable").invokeAs<NominalParameterFn>(empty); return 8; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::RESULT_TYPE_MISMATCH) return 9;
        }
        try { find("freeCallable").invokeAs<NominalResultFn>(empty); return 10; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::RESULT_TYPE_MISMATCH) return 11;
        }
        if (calls - before != 8) return 12;
        if (find("callableResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_CALLABLE_RESULT) return 6;
        if (k_invocation_live_frames() != 0uL) return 7;
        return 0;
    }
    testNontrivial() : int {
        value : int = 7; args : Argument[1]{Argument::capture(value)};
        drops = 0;
        { ordinary : Tracked = trackedResult(7); }
        scoped : int = drops;
        drops = 0;
        ordinaryId : int = trackedResult(7).id;
        temporary : int = drops;
        drops = 0;
        { w : Wrapper = wrapperResult(7); }
        wrapperScoped : int = drops;
        if (scoped < 1 || temporary != scoped || wrapperScoped < scoped) return 1;
        drops = 0;
        {
            typed : Tracked = find("trackedResult").invokeAs<Tracked>(args);
            if (typed.id != 7 || drops != 0) return 2;
        }
        if (drops != scoped || lastDropped != 7) return 3;
        drops = 0;
        id : int = find("trackedResult").invokeAs<Tracked>(args).id;
        if (id != 7 || drops != temporary) return 4;
        drops = 0;
        find("trackedResult").invokeArgs(args);
        if (drops != scoped) return 5;
        drops = 0;
        observer : TrackedObserver;
        find("trackedResult").invokeWithResultArgs(observer, args);
        if (!observer.seen || observer.dropsDuring != 0 || drops != scoped) return 6;
        drops = 0; observer.fail = true;
        try { find("trackedResult").invokeWithResultArgs(observer, args); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != 94) return 8; }
        if (drops != scoped) return 9;
        drops = 0;
        find("wrapperResult").invokeArgs(args);
        if (drops != wrapperScoped) return 10;
        drops = 0;
        try { find("trackedThrowing").invokeAs<Tracked>(args); return 11; }
        catch (error : ProbeError&) { if (error.getCode() != 7) return 12; }
        try { find("trackedThrowing").invokeArgs(args); return 13; }
        catch (error : ProbeError&) { if (error.getCode() != 7) return 14; }
        if (drops != 0 || k_invocation_live_frames() != 0uL) return 15;
        return 0;
    }
    testOwnedResults() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        empty : Argument[0]{};
        drops = 0;
        { ordinary : Tracked! = ownedTrackedResult(value); if (ordinary.id != 81) return 1; }
        if (drops != 1) return 2;
        drops = 0;
        {
            typed : Tracked! = find("ownedTrackedResult").invokeAs<Tracked!>(args);
            if (typed == null || typed.id != 81 || drops != 0) return 3;
        }
        if (drops != 1) return 4;
        drops = 0;
        id : int = find("ownedTrackedResult").invokeAs<Tracked!>(args).id;
        if (id != 81 || drops != 1) return 5;
        drops = 0;
        find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (drops != 1) return 6;
        drops = 0;
        find("ownedTrackedResult").invokeArgs(args);
        if (drops != 1) return 7;
        drops = 0;
        observer : OwnerResultObserver;
        find("ownedTrackedResult").invokeWithResultArgs(observer, args);
        if (!observer.seen || observer.nullSeen || observer.held != null || drops != 1) return 8;
        drops = 0; observer.mode = 2;
        try { find("ownedTrackedResult").invokeWithResultArgs(observer, args); return 9; }
        catch (error : ProbeError&) { if (error.getCode() != 95) return 10; }
        if (drops != 1) return 11;
        drops = 0; observer.mode = 1;
        find("ownedTrackedResult").invokeWithResultArgs(observer, args);
        if (!observer.seen || observer.held == null || observer.held.id != 81 || drops != 0) return 12;
        observer.held = null;
        if (drops != 1) return 13;
        drops = 0; observer.mode = 3;
        try { find("ownedTrackedResult").invokeWithResultArgs(observer, args); return 14; }
        catch (error : ProbeError&) { if (error.getCode() != 95) return 15; }
        if (!observer.seen || observer.held == null || drops != 0) return 16;
        observer.held = null;
        if (drops != 1) return 17;
        drops = 0; observer.mode = 1;
        find("nullTrackedResult").invokeWithResultArgs(observer, empty);
        if (!observer.seen || !observer.nullSeen || observer.held != null || drops != 0) return 18;
        find("nullTrackedResult").invokeArgs(empty);
        find("nullTrackedResult").invokeAs<Tracked!>(empty);
        { absent : Tracked! = find("nullTrackedResult").invokeAs<Tracked!>(empty); if (absent != null) return 19; }
        primitive : int! = find("ownerResult").invokeAs<int!>(empty);
        if (primitive == null || *primitive != 1 || drops != 0) return 20;
        find("ownerResult").invokeArgs(empty);
        find("ownerResult").invokeAs<int!>(empty);
        if (k_invocation_live_frames() != 0uL) return 21;
        return 0;
    }
    testOwnedThrowOperand() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        drops = 0; errorDrops = 0;
        code : int = 0; seen : int = -1;
        try { throw ProbeOwnedError(find("ownedTrackedResult").invokeAs<Tracked!>(args).id); }
        catch (error : ProbeOwnedError&) { code = error.getCode(); seen = errorDrops; }
        if (code != 81) return 1;
        if (seen != 0) return 2;
        if (drops != 1) return 3;
        if (k_invocation_live_frames() != 0uL) return 4;
        return 0;
    }
    testOwnedAliases() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        drops = 0;
        { held : TrackedOwner = find("ownedAliasResult").invokeAs<TrackedOwner>(args);
          if (((Tracked*) held) == null || held.id != 81) return 1; }
        if (drops != 1) return 2;
        drops = 0;
        aliasObserver : AliasResultObserver;
        find("ownedAliasResult").invokeWithResultArgs(aliasObserver, args);
        if (!aliasObserver.seen || drops != 0) return 3;
        aliasObserver.held = null;
        if (drops != 1) return 4;
        drops = 0;
        constObserver : ConstOwnerResultObserver;
        find("ownedConstResult").invokeWithResultArgs(constObserver, args);
        if (!constObserver.seen || drops != 0) return 5;
        constObserver.held = null;
        if (drops != 1) return 6;
        drops = 0;
        find("ownedAliasResult").invokeArgs(args);
        find("ownedConstResult").invokeArgs(args);
        if (drops != 2 || k_invocation_live_frames() != 0uL) return 7;
        before : int = calls;
        try { wrong : Tracked! = find("ownedAliasResult").invokeAs<Tracked!>(args); return 8; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::RESULT_TYPE_MISMATCH) return 9;
        }
        if (calls != before || drops != 2) return 10;
        return 0;
    }
    testOwnedResultUnwind() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        drops = 0;
        try { find("ownedThrowingResult").invokeArgs(args); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 81) return 2; }
        try { dead : Tracked! = find("ownedThrowingResult").invokeAs<Tracked!>(args); return 3; }
        catch (error : ProbeError&) { if (error.getCode() != 81) return 4; }
        if (drops != 0) return 5;
        boomArmed = true;
        try { find("ownedBoomResult").invokeArgs(args); return 6; }
        catch (error : ProbeError&) { if (error.getCode() != 81) return 7; }
        if (drops != 1 || boomArmed) return 8;
        before : int = calls;
        report : rtti::InvocationValidation = find("hiddenOwnerResult").validateArgs(args);
        if (report.getDetail() != rtti::InvocationDetail::VISIBILITY) return 9;
        try { find("hiddenOwnerResult").invokeArgs(args); return 10; }
        catch (error : rtti::InvocationError&) {
            if (error.getDetail() != rtti::InvocationDetail::VISIBILITY) return 11;
        }
        if (calls != before || drops != 1 || k_invocation_live_frames() != 0uL) return 12;
        find("ownedResultNoCleanupAllocation").invokeArgs(args);
        k_invocation_fail_allocation_after(-1L);
        if (drops != 2 || k_invocation_live_frames() != 0uL) return 13;
        return 0;
    }
    forwardOwnedResult(arguments : const Argument[]&) : Tracked! {
        return find("ownedTrackedResult").invokeAs<Tracked!>(arguments);
    }
    laterOwnerArgument() : int { throw ProbeError(96); }
    ownedPair(value : Tracked!, later : int) { ++calls; ownedSeen = value.id + later; }
    scalarPair(value : int, later : int) { ++calls; ownedSeen = value + later; }
    testOwnedTypedTransfers() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        drops = 0;
        { forwarded : Tracked! = forwardOwnedResult(args); if (forwarded.id != 81 || drops != 0) return 1; }
        if (drops != 1) return 2;
        drops = 0;
        target : Tracked! = null;
        target = find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (target == null || target.id != 81 || drops != 0) return 3;
        target = null;
        if (drops != 1) return 4;
        drops = 0;
        consumeTracked(find("ownedTrackedResult").invokeAs<Tracked!>(args));
        if (drops != 1 || ownedSeen != 81) return 5;
        drops = 0;
        try { ownedPair(find("ownedTrackedResult").invokeAs<Tracked!>(args), laterOwnerArgument()); return 6; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 7; }
        if (drops != 1) return 8;
        drops = 0;
        try { scalarPair(find("ownedTrackedResult").invokeAs<Tracked!>(args).id, laterOwnerArgument()); return 9; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 10; }
        if (drops != 1) return 11;
        drops = 0;
        find("ownedAliasResult").invokeAs<TrackedOwner>(args);
        if (drops != 1 || k_invocation_live_frames() != 0uL) return 12;
        return 0;
    }
    testOwnedExpressionBoundaries() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        empty : Argument[0]{};
        report : rtti::InvocationValidation = find("ownedMultiResult").validateArgs(empty);
        if (!report.isValid()) return 1000 + (int) report.getReason() * 100 + (int) report.getDetail();
        drops = 0;
        id : int = ((const Tracked*) find("ownedTrackedResult").invokeAs<Tracked!>(args))->id;
        if (id != 81 || drops != 1) return 1;
        drops = 0;
        try { ignored : int = find("ownedTrackedResult").invokeAs<Tracked!>(args).id + laterOwnerArgument(); return 2; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 3; }
        if (drops != 1) return 4;
        drops = 0;
        if (find("ownedTrackedResult").invokeAs<Tracked!>(args) == null) return 5;
        if (drops != 1) return 6;
        drops = 0;
        i : int = 0;
        for (; i < 3; find("ownedTrackedResult").invokeAs<Tracked!>(args)) {
            if (drops != i) return 7;
            ++i;
        }
        if (drops != 3) return 8;
        drops = 0;
        baseValue : int = ((OwnSecondary!) find("ownedMultiResult").invokeAs<OwnMulti!>(empty)).b;
        if (baseValue != 22 || drops != 1 || lastDropped != 900) return 9;
        primitive : int = *find("ownerResult").invokeAs<int!>(empty);
        if (primitive != 1 || k_invocation_live_frames() != 0uL) return 10;
        return 0;
    }
    struct OwnerInitializedField {
        public id : int;
        OwnerInitializedField(arguments : const Argument[]&)
            : id(find("ownedTrackedResult").invokeAs<Tracked!>(arguments).id) {}
    }
    struct ThrowingOwnerInitializedField {
        public id : int;
        public later : int;
        ThrowingOwnerInitializedField(arguments : const Argument[]&)
            : id(find("ownedTrackedResult").invokeAs<Tracked!>(arguments).id),
              later(laterOwnerArgument()) {}
    }
    testOwnedInitializerAndBranches() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        empty : Argument[0]{};
        drops = 0;
        { field : OwnerInitializedField(args); if (field.id != 81 || drops != 1) return 1; }
        drops = 0;
        try { field : ThrowingOwnerInitializedField(args); return 2; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 3; }
        if (drops != 1) return 4;
        drops = 0;
        if (held : Tracked+ = find("ownedTrackedResult").invokeAs<Tracked!>(args)) {
            if (drops != 1) return 5;
        } else return 6;
        if (held : Tracked+ = find("nullTrackedResult").invokeAs<Tracked!>(empty)) return 7;
        else if (drops != 1) return 8;
        drops = 0;
        i : int = 0;
        while (i < 4) {
            select : bool = (i % 2) == 0;
            id : int = (select ? find("ownedTrackedResult").invokeAs<Tracked!>(args)
                             : find("ownedTrackedResult").invokeAs<Tracked!>(args)).id;
            if (id != 81 || drops != i + 1) return 9;
            ++i;
        }
        drops = 0;
        i = 0;
        while (i < 2) {
            select : bool = i == 0;
            { held : Tracked! = (select ? find("ownedTrackedResult").invokeAs<Tracked!>(args)
                                       : find("ownedTrackedResult").invokeAs<Tracked!>(args));
              if (held.id != 81 || drops != i) return 10; }
            if (drops != i + 1) return 11;
            ++i;
        }
        drops = 0;
        id : int = find("ownedTrackedResult").invokeAs<Tracked!>(args).readId();
        if (id != 81 || drops != 1) return 12;
        drops = 0;
        try { find("ownedTrackedResult").invokeAs<Tracked!>(args).failRead(); return 13; }
        catch (error : ProbeError&) { if (error.getCode() != 97) return 14; }
        if (drops != 1 || k_invocation_live_frames() != 0uL) return 15;
        return 0;
    }
    testOwnedSoftFail() : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = find("ownedSecondaryResult").validateArgs(empty);
        if (!report.isValid()) return 1000 + (int) report.getReason() * 100 + (int) report.getDetail();
        item : Tracked(82);
        next : Tracked* = null;
        args : Argument[1]{Argument::capture(next)};
        i : int = 0;
        while (i < 2) {
            drops = 0;
            if (link : Tracked+ = find("ownedLinkHolder").invokeAs<LinkHolder!>(args).next) {
                if (next == null || link->id != 82 || drops != 1) return 1;
            } else if (next != null || drops != 1) return 2;
            next = &item;
            ++i;
        }
        drops = 0;
        if (link : OtherSecondary+ = (OtherSecondary+) find("ownedSecondaryResult").invokeAs<OwnSecondary!>(empty))
            return 3;
        else if (drops != 1 || lastDropped != 900) return 4;
        drops = 0;
        try {
            if (link : OtherSecondary+ = (OtherSecondary+) find("ownedClassThrowResult").invokeAs<OwnSecondary!>(empty))
                return 5;
            return 6;
        } catch (error : ProbeError&) { if (error.getCode() != 89) return 7; }
        if (drops != 1 || k_invocation_live_frames() != 0uL) return 8;
        return 0;
    }
    struct ObserverHolder { public p : Tracked*; }
    observedPointer(arguments : const Argument[]&) : Tracked* {
        return find("ownedTrackedResult").invokeAs<Tracked!>(arguments);
    }
    observedView(arguments : const Argument[]&) : Tracked? {
        return find("ownedTrackedResult").invokeAs<Tracked!>(arguments);
    }
    observedNamed(arguments : const Argument[]&) result : Tracked* = null {
        result = find("ownedTrackedResult").invokeAs<Tracked!>(arguments);
    }
    observedNamedReturn(arguments : const Argument[]&) result : Tracked* = null {
        return find("ownedTrackedResult").invokeAs<Tracked!>(arguments);
    }
    struct PointerInitializedField {
        public p : Tracked*;
        PointerInitializedField(arguments : const Argument[]&)
            : p(find("ownedTrackedResult").invokeAs<Tracked!>(arguments)) {}
    }
    throwFromBranch(flag : bool, arguments : const Argument[]&) : int {
        if (flag) throw ProbeError(find("ownedTrackedResult").invokeAs<Tracked!>(arguments).id);
        return find("ownedTrackedResult").invokeAs<Tracked!>(arguments).id;
    }
    testOwnedObserverDestinations() : int {
        value : int = 81;
        args : Argument[1]{Argument::capture(value)};
        empty : Argument[0]{};
        item : Tracked(82);
        drops = 0;
        p : Tracked* = find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (p == null || drops != 1) return 1;
        drops = 0;
        v : Tracked? = find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (v == null || drops != 1) return 2;
        drops = 0;
        l : Tracked+ = find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (drops != 1) return 3;
        drops = 0;
        p = &item;
        p = find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (p == null || p == &item || drops != 1) return 4;
        drops = 0;
        p = find("nullTrackedResult").invokeAs<Tracked!>(empty);
        if (p != null || drops != 0) return 6;
        drops = 0;
        p = observedPointer(args);
        if (p == null || drops != 1) return 7;
        drops = 0;
        returnedView : Tracked? = observedView(args);
        if (returnedView == null || drops != 1) return 8;
        drops = 0;
        p = observedNamed(args);
        if (p == null || drops != 1) return 9;
        drops = 0;
        p = observedNamedReturn(args);
        if (p == null || drops != 1) return 10;
        if (k_invocation_live_frames() != 0uL) return 11;
        return 0;
    }
    testOwnedStructuredDestinations() : int {
        value : int = 81;
        args : Argument[1]{Argument::capture(value)};
        drops = 0;
        assigned : ObserverHolder { .p = find("ownedTrackedResult").invokeAs<Tracked!>(args) };
        if (assigned.p == null || drops != 1) return 1;
        drops = 0;
        initialized : PointerInitializedField(args);
        if (initialized.p == null || drops != 1) return 2;
        drops = 0;
        pointers : Tracked*[2]{find("ownedTrackedResult").invokeAs<Tracked!>(args), null};
        if (pointers[0] == null || pointers[1] != null || drops != 1) return 3;
        drops = 0;
        {
            owners : Tracked![2]{find("ownedTrackedResult").invokeAs<Tracked!>(args),
                                 find("ownedTrackedResult").invokeAs<Tracked!>(args)};
            if (drops != 0 || owners[0] == null || owners[1] == null) return 4;
        }
        if (drops != 2) return 5;
        drops = 0;
        if (throwFromBranch(false, args) != 81 || drops != 1) return 6;
        drops = 0;
        try { throwFromBranch(true, args); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != 81) return 8; }
        if (drops != 1) return 9;
        drops = 0;
        try { throw ProbeError(find("ownedTrackedResult").invokeAs<Tracked!>(args).id); }
        catch (error : ProbeError&) { if (error.getCode() != 81) return 10; }
        if (drops != 1) return 11;
        if (k_invocation_live_frames() != 0uL) return 12;
        return 0;
    }
    testOwnedDeleteResults() : int {
        value : int = 81;
        args : Argument[1]{Argument::capture(value)};
        empty : Argument[0]{};
        drops = 0;
        delete find("ownedTrackedResult").invokeAs<Tracked!>(args);
        if (drops != 1 || lastDropped != 81) return 1;
        drops = 0;
        flag : bool = true;
        delete (flag ? find("ownedTrackedResult").invokeAs<Tracked!>(args)
                     : find("ownedTrackedResult").invokeAs<Tracked!>(args));
        if (drops != 1) return 2;
        drops = 0;
        flag = false;
        delete (flag ? find("ownedTrackedResult").invokeAs<Tracked!>(args)
                     : find("ownedTrackedResult").invokeAs<Tracked!>(args));
        if (drops != 1) return 3;
        drops = 0;
        delete (flag ? find("ownedTrackedResult").invokeAs<Tracked!>(args)
                     : find("nullTrackedResult").invokeAs<Tracked!>(empty));
        if (drops != 0) return 4;
        flag = true;
        delete (flag ? find("ownedTrackedResult").invokeAs<Tracked!>(args)
                     : find("nullTrackedResult").invokeAs<Tracked!>(empty));
        if (drops != 1) return 5;
        drops = 0;
        delete find("nullTrackedResult").invokeAs<Tracked!>(empty);
        if (drops != 0) return 6;
        delete find("ownedAliasResult").invokeAs<TrackedOwner>(args);
        if (drops != 1) return 7;
        drops = 0;
        try { delete find("ownedMultiResult").invokeAs<OwnMulti!>(empty); }
        catch (error : ProbeError&) { return 8; }
        if (drops != 1 || lastDropped != 900) return 9;
        if (k_invocation_live_frames() != 0uL) return 10;
        return 0;
    }
    testOwnedArrayPrefix() : int {
        value : int = 81;
        args : Argument[1]{Argument::capture(value)};
        drops = 0;
        try {
            owners : Tracked![2]{find("ownedTrackedResult").invokeAs<Tracked!>(args), ownedThrowingResult(5)};
            return 1;
        } catch (error : ProbeError&) {
            if (error.getCode() != 5) return 2;
        }
        return drops == 1 ? 0 : 3;
    }
    testOwnedClassResults() : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = find("ownedSecondaryResult").validateArgs(empty);
        if (!report.isValid()) return 1000 + (int) report.getReason() * 100 + (int) report.getDetail();
        drops = 0;
        find("ownedSecondaryResult").invokeArgs(empty);
        if (drops != 1 || lastDropped != 900) return 1;
        drops = 0;
        { held : OwnSecondary! = find("ownedSecondaryResult").invokeAs<OwnSecondary!>(empty);
          if (held == null || held.b != 22 || drops != 0) return 2; }
        if (drops != 1 || lastDropped != 900) return 3;
        drops = 0;
        observer : SecondaryResultObserver;
        find("ownedSecondaryResult").invokeWithResultArgs(observer, empty);
        if (!observer.seen || drops != 1) return 4;
        drops = 0; observer.take = true;
        find("ownedSecondaryResult").invokeWithResultArgs(observer, empty);
        if (!observer.seen || observer.held == null || drops != 0) return 5;
        observer.held = null;
        if (drops != 1 || lastDropped != 900) return 6;
        drops = 0;
        try { find("ownedClassThrowResult").invokeArgs(empty); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != 89) return 8; }
        if (drops != 1 || k_invocation_live_frames() != 0uL) return 9;
        drops = 0;
        root : ViewMulti! = new ViewMulti();
        args : Argument[1]{Argument::capture(root)};
        find("holdView").invokeArgs(args);
        if (root != null || viewHeld == null || k_invocation_view_records() != 1uL) return 10;
        find("returnedView").invokeArgs(empty);
        if (viewHeld != null || drops != 1 || lastDropped != 900
            || k_invocation_view_records() != 0uL || k_invocation_live_frames() != 0uL) return 11;
        return 0;
    }
    testOwnedResultRefusal() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        find("ownedTrackedResult").invokeArgs(args);
        refused : int = 0; n : long = 0L;
        while (n < 20L) {
            before : int = calls; dropped : int = drops;
            failed : bool = false;
            k_invocation_fail_allocation_after(n);
            try { find("ownedTrackedResult").invokeArgs(args); }
            catch (error : rtti::InvocationError&) {
                k_invocation_fail_allocation_after(-1L);
                if (error.getReason() != rtti::InvocationReason::ALLOCATION_FAILED) return 1;
                failed = true;
            }
            k_invocation_fail_allocation_after(-1L);
            if (k_invocation_live_frames() != 0uL) return 2;
            if (failed) {
                if (calls != before || drops != dropped) return 3;
                ++refused;
            } else {
                if (calls != before + 1 || drops != dropped + 1) return 4;
                return refused >= 4 ? 0 : 5;
            }
            ++n;
        }
        return 6;
    }
    testNontrivialUnwind() : int {
        value : int = 77; args : Argument[1]{Argument::capture(value)};
        drops77 = 0; boomArmed = false;
        try { pairTemporaries(trackedResult(77), makeBoom(5)); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 5) return 2; }
        ordinary : int = drops77;
        if (ordinary < 1) return 18;
        drops77 = 0; boomArmed = false;
        try { pairTemporaries(find("trackedResult").invokeAs<Tracked>(args), makeBoom(5)); return 3; }
        catch (error : ProbeError&) { if (error.getCode() != 5) return 4; }
        if (drops77 != ordinary) return 5;
        drops77 = 0;
        try { plain : Tracked = trackedResult(77); throw ProbeError(3); }
        catch (error : ProbeError&) { if (error.getCode() != 3) return 6; }
        ordinary = drops77;
        if (ordinary < 1) return 7;
        drops77 = 0;
        try { typed : Tracked = find("trackedResult").invokeAs<Tracked>(args); throw ProbeError(3); }
        catch (error : ProbeError&) { if (error.getCode() != 3) return 8; }
        if (drops77 != ordinary) return 9;
        drops = 0;
        try { dead : Tracked = find("trackedThrowing").invokeAs<Tracked>(args); return 10; }
        catch (error : ProbeError&) { if (error.getCode() != 77) return 11; }
        try { dead : Tracked = trackedThrowing(77); return 12; }
        catch (error : ProbeError&) { if (error.getCode() != 77) return 13; }
        if (drops != 0) return 14;
        drops77 = 0; trackedResult(77); ordinary = drops77;
        observer : TrackedObserver; observer.fail = true;
        drops77 = 0;
        try { find("trackedResult").invokeWithResultArgs(observer, args); return 15; }
        catch (error : ProbeError&) { if (error.getCode() != 94) return 16; }
        if (drops77 != ordinary || k_invocation_live_frames() != 0uL) return 17;
        return 0;
    }
    testHiddenDestructor() : int {
        value : int = 7; args : Argument[1]{Argument::capture(value)};
        before : int = calls; droppedBefore : int = drops;
        report : rtti::InvocationValidation = find("hiddenResult").validateArgs(args);
        if (report.getReason() != rtti::InvocationReason::NOT_INVOKABLE
            || report.getDetail() != rtti::InvocationDetail::VISIBILITY) return 1;
        try { find("hiddenResult").invokeArgs(args); return 2; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::NOT_INVOKABLE
                || error.getDetail() != rtti::InvocationDetail::VISIBILITY) return 3;
        }
        if (calls != before || drops != droppedBefore) return 4;
        returned : const rtti::Type? = find("hiddenResult").getReturnType();
        lifecycle : const rtti::Lifecycle?[]? = returned->getLifecycle();
        if (lifecycle == null) return 5;
        i : unsigned int = 0u;
        while (i < lifecycle->size) {
            if (lifecycle[i]->getOperation() == 0u)
                return (lifecycle[i]->getFlags() & 3u) != 0u ? 0 : 5;
            ++i;
        }
        return 5;
    }
    refusalSweep(typed : bool) : int {
        value : int = 7; args : Argument[1]{Argument::capture(value)};
        find("trackedResult").invokeArgs(args);
        refused : int = 0; n : long = 0L;
        while (n < 16L) {
            callsBefore : int = calls; dropsBefore : int = drops;
            failed : bool = false;
            k_invocation_fail_allocation_after(n);
            try {
                if (typed) { held : Tracked = find("trackedResult").invokeAs<Tracked>(args); }
                else find("trackedResult").invokeArgs(args);
            } catch (error : rtti::InvocationError&) {
                k_invocation_fail_allocation_after(-1L);
                if (error.getReason() != rtti::InvocationReason::ALLOCATION_FAILED) return 1;
                failed = true;
            }
            k_invocation_fail_allocation_after(-1L);
            if (k_invocation_live_frames() != 0uL) return 2;
            if (failed) {
                if (calls != callsBefore || drops != dropsBefore) return 3;
                ++refused;
            } else {
                if (calls != callsBefore + 1 || drops == dropsBefore) return 4;
                break;
            }
            ++n;
        }
        if (n >= 16L) return 5;
        if (typed) return refused >= 2 ? 0 : 6;
        return refused >= 4 ? 0 : 7;
    }
    testPreEntryRefusal() : int {
        code : int = refusalSweep(false);
        if (code != 0) return code;
        code = refusalSweep(true);
        return code == 0 ? 0 : 10 + code;
    }
    testReuse() : int {
        value : int = 10; args : Argument[1]{Argument::capture(value)};
        find("intIdentity").invokeAs<int>(args);
        method : const Function& = lookup(service.getClass().getFunctions(), "nonvirtual");
        other : Service;
        other.bias = 90;
        firstReceiver : Argument = Argument::capture(service);
        secondReceiver : Argument = Argument::capture(other);
        method.invokeOnAs<int>(firstReceiver, args);
        before : unsigned long = k_invocation_plan_count();
        i : int = 0;
        while (i < 100) {
            value = i;
            if (find("addOne").invokeAs<int>(args) != i + 1) return 1;
            if (method.invokeOnAs<int>(firstReceiver, args) != i + 220) return 3;
            if (method.invokeOnAs<int>(secondReceiver, args) != i + 290) return 4;
            ++i;
        }
        if (k_invocation_plan_count() != before || k_invocation_live_frames() != 0uL) return 2;
        return 0;
    }
    testOffsets() : int {
        offsets : Offsets;
        value : int = 5; args : Argument[1]{Argument::capture(value)};
        empty : Argument[0]{};
        serviceView : Service& = offsets;
        paddingView : Padding& = offsets;
        serviceMethods : const Function?[]? = service.getClass().getFunctions();
        compute : const Function& = lookup(serviceMethods, "compute");
        nonvirtual : const Function& = lookup(serviceMethods, "nonvirtual");
        pairMaker : const Function& = lookup(serviceMethods, "makePair");
        secondary : Argument = Argument::capture(serviceView);
        complete : Argument = Argument::capture(offsets);
        completePtr : Offsets* = &offsets;
        servicePtr : Service* = &serviceView;
        if (((const byte*) servicePtr) == ((const byte*) completePtr)) return 10;
        if (servicePtr->bias != 44) return 11;
        if (compute.invokeOnAs<int>(secondary, args) != 203 || marker != 10) return 1;
        if (compute.invokeOnAs<int>(complete, args) != 203) return 2;
        if (compute.invokeOnAs<int>(secondary, args) != serviceView.compute(value)) return 3;
        if (nonvirtual.invokeOnAs<int>(secondary, args) != 249 || marker != 7) return 4;
        pair : Pair = pairMaker.invokeOnAs<Pair>(secondary, args);
        ordinaryPair : Pair = serviceView.makePair(value);
        if (pair.first != 167L || pair.second != 36) return 5;
        if (pair.first != ordinaryPair.first || pair.second != ordinaryPair.second) return 6;
        offsets.bias = 7; offsets.extra = 2; offsets.padding = 11L;
        if (compute.invokeOnAs<int>(secondary, args) != 25) return 7;
        probe : Padding;
        paddingValue : const Function& = lookup(probe.getClass().getFunctions(), "paddingValue");
        primary : Argument = Argument::capture(paddingView);
        if (paddingValue.invokeOnAs<int>(primary, empty) != 11) return 8;
        constView : const Service& = offsets;
        constReceiver : Argument = Argument::capture(constView);
        before : int = calls;
        if (compute.validateOnArgs(constReceiver, args).getReason()
            != rtti::InvocationReason::CONST_VIOLATION || calls != before) return 9;
        return 0;
    }
    testDecodeComplete() : int {
        offsets : Offsets;
        serviceView : Service& = offsets;
        paddingView : Padding& = offsets;
        if (!(String(serviceView.getClass().getName()) == String("Offsets"))) return 1;
        if (!(String(paddingView.getClass().getName()) == String("Offsets"))) return 2;
        rootView : Root& = diamond;
        if (!(String(rootView.getClass().getName()) == String("Diamond"))) return 3;
        left : Left& = repeated; leftRoot : Root& = left;
        right : Right& = repeated; rightRoot : Root& = right;
        if (!(String(leftRoot.getClass().getName()) == String("Repeated"))) return 4;
        if (!(String(rightRoot.getClass().getName()) == String("Repeated"))) return 5;
        value : int = 5; args : Argument[1]{Argument::capture(value)};
        compute : const Function& = lookup(service.getClass().getFunctions(), "compute");
        missing : Service* = null;
        nullReceiver : Argument = Argument::capture(missing);
        before : int = calls;
        report : rtti::InvocationValidation = compute.validateOnArgs(nullReceiver, args);
        if (report.getReason() != rtti::InvocationReason::NULL_NOT_ALLOWED
            || report.getIndex() != -2) return 6;
        try { compute.invokeOnAs<int>(nullReceiver, args); return 7; }
        catch (error : rtti::InvocationError&) {
            if (error.getReason() != rtti::InvocationReason::NULL_NOT_ALLOWED) return 8;
        }
        if (calls != before) return 9;
        return 0;
    }
    scribble() : long {
        pad : long[64];
        i : unsigned int = 0u;
        while (i < 64u) { pad[i] = -2459565876494606883L; ++i; }
        return pad[3];
    }
    expectedFresh(round : int) : int {
        if ((round % 2) == 0) return 5 * round + 224;
        return 3 * round + 501;
    }
    reuseOnce(compute : const Function&, round : int) : int {
        value : int = round * 3 + 1; args : Argument[1]{Argument::capture(value)};
        fresh : Offsets; plain : Derived;
        fresh.bias = round + 100; fresh.extra = round;
        offsetsView : Service& = fresh; derivedView : Service& = plain;
        if ((round % 2) == 0) {
            offsetsReceiver : Argument = Argument::capture(offsetsView);
            return compute.invokeOnAs<int>(offsetsReceiver, args);
        }
        derivedReceiver : Argument = Argument::capture(derivedView);
        return compute.invokeOnAs<int>(derivedReceiver, args);
    }
    testFreshStorage() : int {
        compute : const Function& = lookup(service.getClass().getFunctions(), "compute");
        if (reuseOnce(compute, 0) != expectedFresh(0)) return 1;
        if (reuseOnce(compute, 1) != expectedFresh(1)) return 2;
        before : unsigned long = k_invocation_plan_count();
        round : int = 2;
        while (round < 66) {
            if (scribble() == 0L) return 5;
            if (reuseOnce(compute, round) != expectedFresh(round)) return 3;
            ++round;
        }
        if (k_invocation_plan_count() != before || k_invocation_live_frames() != 0uL) return 4;
        return 0;
    }
    phaseClear(log : PhaseLog&) {
        log.tagOrdinary = -1; log.tagReflected = -2; log.ownOrdinary = -1;
        log.ownReflected = -2; log.reason = 0; log.detail = 0;
        log.viewReflected = -2; log.midTagOrdinary = -1; log.midTagReflected = -2;
    }
    phaseWalk() {
        leaf : PhaseLeaf;
        mid : PhaseMid& = leaf; side : PhaseSibling& = leaf;
        midRoot : PhaseRoot& = mid; sideRoot : PhaseRoot& = side;
        midPtr : PhaseRoot* = &midRoot; sidePtr : PhaseRoot* = &sideRoot;
        phaseSharedRoot = ((const byte*) midPtr) == ((const byte*) sidePtr);
    }
    phaseMatches(log : const PhaseLog&, hasMid : bool) : bool {
        if (log.reason != 0 || log.tagReflected != log.tagOrdinary) return false;
        if (!hasMid) return true;
        return log.viewReflected == log.tagOrdinary && log.midTagReflected == log.midTagOrdinary
            && log.ownReflected == log.ownOrdinary;
    }
    phaseCode(log : const PhaseLog&) : int { return log.reason * 1000 + log.detail; }
    phaseFailure() : int {
        code : int = phaseCode(logRootCtor);
        if (code == 0) code = phaseCode(logMidCtor);
        if (code == 0) code = phaseCode(logLeafCtor);
        if (code == 0) code = phaseCode(logLeafDtor);
        if (code == 0) code = phaseCode(logMidDtor);
        if (code == 0) code = phaseCode(logRootDtor);
        return code;
    }
    testPhaseLifecycle() : int {
        phaseClear(logRootCtor); phaseClear(logMidCtor); phaseClear(logLeafCtor);
        phaseClear(logLeafDtor); phaseClear(logMidDtor); phaseClear(logRootDtor);
        phaseRootCtors = 0; phaseRootDtors = 0; phaseSharedRoot = false;
        phaseArmed = true;
        phaseWalk();
        phaseArmed = false;
        if (!phaseSharedRoot) return 12;
        if (phaseRootCtors != 1 || phaseRootDtors != 1) return 13;
        if (!phaseMatches(logRootCtor, false)) return 1;
        if (!phaseMatches(logMidCtor, true)) return 2;
        if (!phaseMatches(logLeafCtor, true)) return 3;
        if (!phaseMatches(logLeafDtor, true)) return 4;
        if (!phaseMatches(logMidDtor, true)) return 5;
        if (!phaseMatches(logRootDtor, false)) return 6;
        // Base construction retains per-subobject tables; destruction keeps the finalized tables.
        if (logRootCtor.tagOrdinary != 1005 || logRootDtor.tagOrdinary != 3005) return 7;
        if (logMidCtor.tagOrdinary != 1005 || logMidCtor.midTagOrdinary != 2005
            || logMidCtor.ownOrdinary != 2505) return 8;
        if (logLeafCtor.tagOrdinary != 1005 || logLeafCtor.midTagOrdinary != 2005
            || logLeafCtor.ownOrdinary != 2505) return 9;
        if (logLeafDtor.tagOrdinary != 3005 || logLeafDtor.midTagOrdinary != 3005
            || logLeafDtor.ownOrdinary != 3505) return 10;
        if (logMidDtor.tagOrdinary != 3005 || logMidDtor.midTagOrdinary != 3005
            || logMidDtor.ownOrdinary != 3505) return 11;
        return 0;
    }
    struct TrivPoint {
        public x : int;
        public y : long;
        public observed : int*;
        TrivPoint() : x(0), y(0L), observed(&calls) {}
        TrivPoint(a : int, b : long) : x(a), y(b), observed(&calls) {}
        TrivPoint(other : const TrivPoint&) : x(other.x), y(other.y), observed(other.observed) {}
    }
    union TrivMixed { n : int; p : TrivPoint; a : int[2]; }
    union TrivResource { n : int; t : Nontrivial; }
    union TrivPointer { n : int; p : int*; }
    union TrivCallable { n : int; f : *():int; }
    colorsResult() : Color[2] { ++calls; result : Color[2]{Color::BLUE, Color::RED}; return result; }
    pointsResult() : TrivPoint[2] {
        ++calls;
        result : TrivPoint[2]{TrivPoint(1, 10L), TrivPoint(2, 20L)};
        return result;
    }
    gridResult() : int[2][2] {
        ++calls;
        result : int[2][2];
        result[0][0] = 1; result[0][1] = 2; result[1][0] = 3; result[1][1] = 4;
        return result;
    }
    mixedResult() : TrivMixed { ++calls; result : TrivMixed; result.p = TrivPoint(5, 50L); return result; }
    mixedArrayResult() : TrivMixed {
        ++calls;
        payload : int[2]{8, 9};
        result : TrivMixed;
        result.a = payload;
        return result;
    }
    mixedsResult() : TrivMixed[2] {
        ++calls;
        result : TrivMixed[2];
        result[0].n = 7;
        result[1].p = TrivPoint(6, 60L);
        return result;
    }
    resourceArrayResult() : Nontrivial[2] { ++calls; result : Nontrivial[2]; return result; }
    bigResourceResult() : Nontrivial[128] { ++calls; result : Nontrivial[128]; return result; }
    trail : int = 0;
    failId : int = -1;
    failHigh : int = -1;
    failLow : int = -1;
    struct Cell {
        public id : int;
        ~Cell() {
            ++drops; trail = trail * 10 + id;
            if (id == failId) { failId = -1; throw ProbeError(96); }
            if (id == failHigh) { failHigh = -1; throw ProbeError(93); }
            if (id == failLow) { failLow = -1; throw ProbeError(92); }
        }
    }
    cellsResult() : Cell[3] {
        ++calls;
        result : Cell[3];
        result[0].id = 1; result[1].id = 2; result[2].id = 3;
        return result;
    }
    cellsThrowing(code : int) : Cell[3] { ++calls; guard : Scope; throw ProbeError(code); }
    cellGridResult() : Cell[2][2] {
        ++calls;
        result : Cell[2][2];
        result[0][0].id = 1; result[0][1].id = 2; result[1][0].id = 3; result[1][1].id = 4;
        return result;
    }
    ownerGridResult() : Tracked![2][2] {
        ++calls;
        result : Tracked![2][2]{{new Tracked(10), new Tracked(11)}, {new Tracked(12), new Tracked(13)}};
        return result;
    }
    struct Slot {
        public box : Tracked! = null;
        public id : int = 0;
        Slot() {}
        ~Slot() { ++drops; trail = trail * 10 + id; }
    }
    oneSlot(id : int) : Slot[1] { ++calls; result : Slot[1]; result[0].id = id; return result; }
    emptySlotsResult() : Slot[3] {
        ++calls;
        result : Slot[3];
        result[0].id = 1; result[1].id = 2; result[2].id = 3;
        sink : Slot[3];
        sink = #result;
        return result;
    }
    slotsPartialResult() : Slot[3] {
        ++calls;
        result : Slot[3];
        result[0].id = 1; result[1].id = 2; result[2].id = 3;
        sink : Slot[3];
        sink = #result;
        result = oneSlot(4);
        return result;
    }
    oneOwner(id : int) : Tracked![1] { ++calls; result : Tracked![1]{new Tracked(id)}; return result; }
    ownersResult() : Tracked![2] {
        ++calls;
        result : Tracked![2]{new Tracked(10), new Tracked(11)};
        return result;
    }
    ownersPartialResult() : Tracked![3] {
        ++calls;
        result : Tracked![3]{new Tracked(40), new Tracked(41), new Tracked(42)};
        sink : Tracked![3]{new Tracked(1), new Tracked(2), new Tracked(3)};
        sink = #result;
        result = oneOwner(43);
        return result;
    }
    primitiveOwnersResult() : int![2] { ++calls; result : int![2]{new int(5), new int(6)}; return result; }
    classOwnersResult() : OwnMulti![2] {
        ++calls;
        result : OwnMulti![2]{new OwnMulti(), new OwnMulti()};
        return result;
    }
    boomOwnersResult() : Boom![2] {
        ++calls;
        result : Boom![2]{new Boom(1), new Boom(2)};
        return result;
    }
    ownersThrowing(code : int) : Tracked![2] {
        ++calls;
        result : Tracked![2]{new Tracked(1), new Tracked(2)};
        throw ProbeError(code);
    }
    unionArrayResult() : TrivResource[2] { ++calls; result : TrivResource[2]; return result; }
    struct Fault {
        public id : int;
        ~Fault() { ++drops; throw ProbeError(id); }
    }
    faultsResult() : Fault[64] {
        ++calls;
        result : Fault[64];
        n : int = 0;
        while (n < 64) { result[n].id = n + 1; ++n; }
        return result;
    }
    hugeFaultsResult() : Fault[4096] {
        ++calls;
        result : Fault[4096];
        n : int = 0;
        while (n < 4096) { result[n].id = n + 1; ++n; }
        return result;
    }
    oneFaultResult() : Fault[1] { ++calls; result : Fault[1]; result[0].id = 1; return result; }
    hugeNontrivialResult() : Nontrivial[4096] { ++calls; result : Nontrivial[4096]; return result; }
    class ResourceArrayObserver : public rtti::InvocationObserver {
        public mode : int = 0;
        public entered : bool = false;
        public ok : bool = false;
        public fail : bool = false;
        public dropsDuring : int = -1;
        public ResourceArrayObserver() {}
        public override onVoid() { entered = true; ok = false; }
        public override onValue(argument : const Argument&) {
            entered = true;
            dropsDuring = drops;
            ok = argument.isBound() && argument.canRead() && !argument.canMutate()
                && !argument.canTakeOwner()
                && argument.getLogicalType()->getKind() == rtti::TypeKind::SIZED_ARRAY;
            if (mode == 1)
                ok = ok && argument.read<Cell[3]>().size == 3u
                    && argument.read<Cell[3]>()[0].id == 1 && argument.read<Cell[3]>()[2].id == 3;
            else if (mode == 2)
                ok = ok && argument.read<Slot[3]>().size == 1u && argument.read<Slot[3]>()[0].id == 4;
            else if (mode == 3)
                ok = ok && argument.read<Tracked![2]>().size == 2u
                    && argument.read<Tracked![2]>()[0].id == 10
                    && argument.read<Tracked![2]>()[1].id == 11;
            else if (mode == 4)
                ok = ok && argument.read<Tracked![3]>().size == 1u
                    && argument.read<Tracked![3]>()[0].id == 43;
            else if (mode == 5)
                ok = ok && argument.read<int![2]>().size == 2u
                    && *argument.read<int![2]>()[0] == 5 && *argument.read<int![2]>()[1] == 6;
            else if (mode == 6)
                ok = ok && argument.read<Cell[2][2]>().size == 2u
                    && argument.read<Cell[2][2]>()[1].size == 2u
                    && argument.read<Cell[2][2]>()[1][1].id == 4;
            else if (mode == 7)
                ok = ok && argument.read<Tracked![2][2]>().size == 2u
                    && argument.read<Tracked![2][2]>()[1][0].id == 12;
            else if (mode == 8)
                ok = ok && argument.read<Slot[3]>().size == 0u;
            if (fail) throw ProbeError(99);
        }
    }
    /* Allocation failures before entry; returns the refusal count or a negative diagnostic. */
    resourceSweep(function : const Function&) : int {
        empty : Argument[0]{};
        refused : int = 0; n : long = 0L;
        while (n < 40L) {
            before : int = calls; dropped : int = drops;
            failed : bool = false;
            k_invocation_fail_allocation_after(n);
            try { function.invokeArgs(empty); }
            catch (error : rtti::InvocationError&) {
                k_invocation_fail_allocation_after(-1L);
                if (error.getReason() != rtti::InvocationReason::ALLOCATION_FAILED) return -1;
                failed = true;
            }
            k_invocation_fail_allocation_after(-1L);
            if (k_invocation_live_frames() != 0uL) return -2;
            if (failed) {
                if (calls != before || drops != dropped) return -3;
                ++refused;
            } else {
                return calls == before + 1 && drops > dropped ? refused : -4;
            }
            ++n;
        }
        return -5;
    }
    resourceUnionResult() : TrivResource { ++calls; result : TrivResource; result.n = 1; return result; }
    pointerUnionResult() : TrivPointer { ++calls; result : TrivPointer; result.n = 1; return result; }
    callableUnionResult() : TrivCallable { ++calls; result : TrivCallable; result.n = 1; return result; }
    arrayThrowing(code : int) : int[2] { ++calls; guard : Scope; throw ProbeError(code); }
    unionThrowing(code : int) : TrivMixed { ++calls; guard : Scope; throw ProbeError(code); }
    class PlainObserver : public rtti::InvocationObserver {
        public mode : int = 0;
        public entered : bool = false;
        public ok : bool = false;
        public fail : bool = false;
        public PlainObserver() {}
        public override onVoid() { entered = true; ok = false; }
        public override onValue(argument : const Argument&) {
            entered = true;
            ok = argument.isBound() && argument.canRead() && !argument.canMutate()
                && !argument.canTakeOwner();
            kind : rtti::TypeKind = argument.getLogicalType()->getKind();
            if (mode == 1)
                ok = ok && kind == rtti::TypeKind::SIZED_ARRAY
                    && argument.read<int[2]>().size == 2u
                    && argument.read<int[2]>()[0] == 3 && argument.read<int[2]>()[1] == 4;
            else if (mode == 2)
                ok = ok && kind == rtti::TypeKind::SIZED_ARRAY
                    && argument.read<Color[2]>().size == 2u
                    && argument.read<Color[2]>()[0] == Color::BLUE
                    && argument.read<Color[2]>()[1] == Color::RED;
            else if (mode == 3)
                ok = ok && kind == rtti::TypeKind::SIZED_ARRAY
                    && argument.read<TrivPoint[2]>().size == 2u
                    && argument.read<TrivPoint[2]>()[0].x == 1 && argument.read<TrivPoint[2]>()[0].y == 10L
                    && argument.read<TrivPoint[2]>()[1].x == 2 && argument.read<TrivPoint[2]>()[1].y == 20L
                    && argument.read<TrivPoint[2]>()[0].observed == &calls
                    && argument.read<TrivPoint[2]>()[1].observed == &calls;
            else if (mode == 4)
                ok = ok && kind == rtti::TypeKind::SIZED_ARRAY
                    && argument.read<int[2][2]>().size == 2u && argument.read<int[2][2]>()[0].size == 2u
                    && argument.read<int[2][2]>()[1].size == 2u
                    && argument.read<int[2][2]>()[0][0] == 1 && argument.read<int[2][2]>()[0][1] == 2
                    && argument.read<int[2][2]>()[1][0] == 3 && argument.read<int[2][2]>()[1][1] == 4;
            else if (mode == 5)
                ok = ok && kind == rtti::TypeKind::UNION
                    && argument.read<TrivMixed>().p.x == 5 && argument.read<TrivMixed>().p.y == 50L
                    && argument.read<TrivMixed>().p.observed == &calls;
            else if (mode == 6)
                ok = ok && kind == rtti::TypeKind::SIZED_ARRAY
                    && argument.read<TrivMixed[2]>().size == 2u
                    && argument.read<TrivMixed[2]>()[0].n == 7 && argument.read<TrivMixed[2]>()[1].p.y == 60L
                    && argument.read<TrivMixed[2]>()[1].p.observed == &calls;
            else if (mode == 7)
                ok = ok && kind == rtti::TypeKind::UNION
                    && argument.read<TrivMixed>().a.size == 2u
                    && argument.read<TrivMixed>().a[0] == 8 && argument.read<TrivMixed>().a[1] == 9;
            if (fail) throw ProbeError(3101);
        }
    }
    observePlain(function : const Function&, mode : int) : bool {
        empty : Argument[0]{};
        observer : PlainObserver;
        observer.mode = mode;
        function.invokeWithResultArgs(observer, empty);
        return observer.entered && observer.ok;
    }
    testPlainResults() : int {
        empty : Argument[0]{};
        before : int = calls;
        if (!find("arrayResult").validateArgs(empty).isValid()) return 1;
        if (!find("colorsResult").validateArgs(empty).isValid()) return 2;
        if (!find("pointsResult").validateArgs(empty).isValid()) return 3;
        if (!find("gridResult").validateArgs(empty).isValid()) return 4;
        if (!find("mixedResult").validateArgs(empty).isValid()) return 5;
        if (!find("mixedsResult").validateArgs(empty).isValid()) return 6;
        if (!find("mixedArrayResult").validateArgs(empty).isValid()) return 23;
        if (calls != before) return 7;
        ints : int[2];
        ints = arrayResult();
        typedInts : int[2];
        typedInts = find("arrayResult").invokeAs<int[2]>(empty);
        if (ints.size != 2u || typedInts.size != 2u
            || typedInts[0] != ints[0] || typedInts[1] != ints[1] || ints[1] != 4) return 8;
        colors : Color[2];
        colors = colorsResult();
        typedColors : Color[2];
        typedColors = find("colorsResult").invokeAs<Color[2]>(empty);
        if (colors.size != 2u || typedColors.size != 2u
            || typedColors[0] != colors[0] || typedColors[1] != colors[1] || colors[0] != Color::BLUE) return 9;
        points : TrivPoint[2];
        points = pointsResult();
        typedPoints : TrivPoint[2];
        typedPoints = find("pointsResult").invokeAs<TrivPoint[2]>(empty);
        if (points.size != 2u || typedPoints.size != 2u
            || typedPoints[0].x != points[0].x || typedPoints[0].y != points[0].y
            || typedPoints[1].x != points[1].x || typedPoints[1].y != points[1].y
            || points[1].y != 20L || points[0].observed != &calls
            || typedPoints[0].observed != &calls || typedPoints[1].observed != &calls) return 10;
        grid : int[2][2];
        grid = gridResult();
        typedGrid : int[2][2];
        typedGrid = find("gridResult").invokeAs<int[2][2]>(empty);
        if (grid.size != 2u || grid[0].size != 2u || grid[1].size != 2u
            || typedGrid.size != 2u || typedGrid[0].size != 2u || typedGrid[1].size != 2u
            || typedGrid[0][0] != grid[0][0] || typedGrid[0][1] != grid[0][1]
            || typedGrid[1][0] != grid[1][0] || typedGrid[1][1] != grid[1][1]
            || grid[0][1] != 2 || grid[1][0] != 3) return 11;
        mixed : TrivMixed = mixedResult();
        typedMixed : TrivMixed = find("mixedResult").invokeAs<TrivMixed>(empty);
        if (typedMixed.index() != mixed.index() || typedMixed.p.x != mixed.p.x
            || typedMixed.p.y != mixed.p.y || mixed.p.y != 50L
            || mixed.p.observed != &calls || typedMixed.p.observed != &calls) return 12;
        mixeds : TrivMixed[2];
        mixeds = mixedsResult();
        typedMixeds : TrivMixed[2];
        typedMixeds = find("mixedsResult").invokeAs<TrivMixed[2]>(empty);
        if (mixeds.size != 2u || typedMixeds.size != 2u
            || typedMixeds[0].index() != mixeds[0].index() || typedMixeds[1].index() != mixeds[1].index()
            || typedMixeds[0].n != mixeds[0].n || typedMixeds[1].p.y != mixeds[1].p.y
            || mixeds[0].n != 7 || mixeds[1].p.y != 60L
            || mixeds[1].p.observed != &calls || typedMixeds[1].p.observed != &calls) return 13;
        mixedArray : TrivMixed = mixedArrayResult();
        typedMixedArray : TrivMixed = find("mixedArrayResult").invokeAs<TrivMixed>(empty);
        if (mixedArray.index() != typedMixedArray.index() || (int) mixedArray.index() != 2
            || mixedArray.a.size != 2u || typedMixedArray.a.size != 2u
            || mixedArray.a[0] != 8 || mixedArray.a[1] != 9
            || typedMixedArray.a[0] != 8 || typedMixedArray.a[1] != 9) return 25;
        if (calls != before + 14) return 14;
        find("arrayResult").invokeArgs(empty);
        find("colorsResult").invokeArgs(empty);
        find("pointsResult").invokeArgs(empty);
        find("gridResult").invokeArgs(empty);
        find("mixedResult").invokeArgs(empty);
        find("mixedsResult").invokeArgs(empty);
        find("mixedArrayResult").invokeArgs(empty);
        if (calls != before + 21) return 15;
        if (!observePlain(find("arrayResult"), 1)) return 16;
        if (!observePlain(find("colorsResult"), 2)) return 17;
        if (!observePlain(find("pointsResult"), 3)) return 18;
        if (!observePlain(find("gridResult"), 4)) return 19;
        if (!observePlain(find("mixedResult"), 5)) return 20;
        if (!observePlain(find("mixedsResult"), 6)) return 21;
        if (!observePlain(find("mixedArrayResult"), 7)) return 24;
        if (calls != before + 28 || k_invocation_live_frames() != 0uL) return 22;
        return 0;
    }
    testPlainThrows() : int {
        code : int = 41;
        args : Argument[1]{Argument::capture(code)}; empty : Argument[0]{};
        before : int = calls;
        drops = 0;
        try { ordinary : int[2]; ordinary = arrayThrowing(41); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 2; }
        ordinaryDrops : int = drops;
        if (ordinaryDrops < 1) return 3;
        drops = 0;
        try { typed : int[2]; typed = find("arrayThrowing").invokeAs<int[2]>(args); return 4; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 5; }
        if (drops != ordinaryDrops) return 6;
        drops = 0;
        try { find("arrayThrowing").invokeArgs(args); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 8; }
        if (drops != ordinaryDrops) return 9;
        arrayObserver : PlainObserver;
        arrayObserver.mode = 1;
        drops = 0;
        try { find("arrayThrowing").invokeWithResultArgs(arrayObserver, args); return 10; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 11; }
        if (drops != ordinaryDrops || arrayObserver.entered) return 12;
        drops = 0;
        try { ordinaryUnion : TrivMixed = unionThrowing(41); return 13; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 14; }
        if (drops != ordinaryDrops) return 15;
        drops = 0;
        try { typedUnion : TrivMixed = find("unionThrowing").invokeAs<TrivMixed>(args); return 16; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 17; }
        if (drops != ordinaryDrops) return 18;
        unionObserver : PlainObserver;
        unionObserver.mode = 5;
        drops = 0;
        try { find("unionThrowing").invokeWithResultArgs(unionObserver, args); return 19; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 20; }
        if (drops != ordinaryDrops || unionObserver.entered) return 21;
        if (calls != before + 7 || k_invocation_live_frames() != 0uL) return 22;
        observer : PlainObserver;
        observer.mode = 1;
        observer.fail = true;
        try { find("arrayResult").invokeWithResultArgs(observer, empty); return 23; }
        catch (error : ProbeError&) { if (error.getCode() != 3101) return 24; }
        observer.mode = 5;
        try { find("mixedResult").invokeWithResultArgs(observer, empty); return 25; }
        catch (error : ProbeError&) { if (error.getCode() != 3101) return 26; }
        if (!observer.entered || k_invocation_live_frames() != 0uL) return 27;
        return 0;
    }
    testResourceCells() : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = find("cellsResult").validateArgs(empty);
        if (!report.isValid()) return 1000 + (int) report.getReason() * 100 + (int) report.getDetail();
        drops = 0; trail = 0;
        cellsResult();
        ordinaryDrops : int = drops; ordinaryTrail : int = trail;
        if (ordinaryDrops != 3 || ordinaryTrail != 321) return 1;
        drops = 0; trail = 0;
        find("cellsResult").invokeArgs(empty);
        if (drops != ordinaryDrops || trail != ordinaryTrail) return 2;
        drops = 0; trail = 0;
        shapeStatement : int = 0; shapeDrops : int = 0; shapeTrail : int = 0;
        {
            ordinaryHeld : Cell[3];
            ordinaryHeld = cellsResult();
            shapeStatement = drops;
        }
        shapeDrops = drops; shapeTrail = trail;
        drops = 0; trail = 0;
        {
            typed : Cell[3];
            typed = find("cellsResult").invokeAs<Cell[3]>(empty);
            if (typed.size != 3u || typed[0].id != 1 || typed[2].id != 3) return 3;
            if (drops != shapeStatement) return 40;
        }
        if (drops != shapeDrops || trail != shapeTrail) return 4;
        drops = 0; trail = 0;
        find("cellsResult").invokeAs<Cell[3]>(empty);
        if (drops != ordinaryDrops || trail != ordinaryTrail) return 5;
        observer : ResourceArrayObserver; observer.mode = 1;
        drops = 0; trail = 0;
        find("cellsResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || observer.dropsDuring != 0) return 6;
        if (drops != ordinaryDrops || trail != ordinaryTrail) return 7;
        if (k_invocation_live_frames() != 0uL) return 8;
        return 0;
    }
    testResourceCellAssign() : int {
        empty : Argument[0]{};
        ordinaryStatement : int = 0;
        drops = 0; trail = 0;
        {
            dest : Cell[3];
            dest[0].id = 7; dest[1].id = 8; dest[2].id = 9;
            dest = cellsResult();
            ordinaryStatement = drops;
            if (dest[0].id != 1 || dest[2].id != 3) return 1;
        }
        ordinaryDrops : int = drops; ordinaryTrail : int = trail;
        if (ordinaryDrops < 6) return 2;
        drops = 0; trail = 0;
        {
            dest : Cell[3];
            dest[0].id = 7; dest[1].id = 8; dest[2].id = 9;
            dest = find("cellsResult").invokeAs<Cell[3]>(empty);
            if (drops != ordinaryStatement) return 3;
            if (dest[0].id != 1 || dest[2].id != 3) return 4;
        }
        if (drops != ordinaryDrops || trail != ordinaryTrail) return 5;
        return k_invocation_live_frames() == 0uL ? 0 : 6;
    }
    testResourceCellUnwind() : int {
        empty : Argument[0]{};
        failId = 2; drops = 0; trail = 0;
        try { cellsResult(); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 2; }
        ordinaryDrops : int = drops; ordinaryTrail : int = trail;
        if (failId != -1 || ordinaryDrops != 3 || ordinaryTrail != 321) return 3;
        failId = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeArgs(empty); return 4; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 5; }
        if (failId != -1 || drops != ordinaryDrops || trail != ordinaryTrail) return 6;
        failId = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeAs<Cell[3]>(empty); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 8; }
        if (failId != -1 || drops != ordinaryDrops || trail != ordinaryTrail) return 9;
        observer : ResourceArrayObserver; observer.mode = 1;
        failId = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeWithResultArgs(observer, empty); return 10; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 11; }
        if (!observer.ok || failId != -1 || drops != ordinaryDrops || trail != ordinaryTrail) return 12;
        observer.fail = true; drops = 0; trail = 0;
        try { find("cellsResult").invokeWithResultArgs(observer, empty); return 13; }
        catch (error : ProbeError&) { if (error.getCode() != 99) return 14; }
        if (!observer.entered || observer.dropsDuring != 0) return 15;
        if (drops != 3 || trail != 321) return 16;
        code : int = 41; args : Argument[1]{Argument::capture(code)};
        drops = 0;
        try { cellsThrowing(code); return 17; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 18; }
        guardDrops : int = drops;
        drops = 0; trail = 0;
        try { find("cellsThrowing").invokeAs<Cell[3]>(args); return 19; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 20; }
        if (drops != guardDrops || trail != 0) return 21;
        return k_invocation_live_frames() == 0uL ? 0 : 22;
    }
    /* Several leaf destructors throw: every leaf is still released once, in reverse order, and
       each RTTI delivery propagates the very exception the ordinary call propagates. */
    testResourceCellMultiThrow() : int {
        empty : Argument[0]{};
        failHigh = 3; failLow = 2; drops = 0; trail = 0;
        winner : int = 0;
        try { cellsResult(); return 1; }
        catch (error : ProbeError&) { winner = error.getCode(); }
        if (winner != 92) return 2;
        if (failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 3;
        failHigh = 3; failLow = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeArgs(empty); return 4; }
        catch (error : ProbeError&) { if (error.getCode() != winner) return 5; }
        if (failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 6;
        failHigh = 3; failLow = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeAs<Cell[3]>(empty); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != winner) return 8; }
        if (failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 9;
        observer : ResourceArrayObserver; observer.mode = 1;
        failHigh = 3; failLow = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeWithResultArgs(observer, empty); return 10; }
        catch (error : ProbeError&) { if (error.getCode() != winner) return 11; }
        if (!observer.ok || failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 12;
        failId = 1; failHigh = 3; failLow = 2; drops = 0; trail = 0;
        ordinaryAll : int = 0;
        try { cellsResult(); return 13; }
        catch (error : ProbeError&) { ordinaryAll = error.getCode(); }
        if (failId != -1 || failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 14;
        failId = 1; failHigh = 3; failLow = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeAs<Cell[3]>(empty); return 15; }
        catch (error : ProbeError&) { if (error.getCode() != ordinaryAll) return 16; }
        if (failId != -1 || failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 17;
        return k_invocation_live_frames() == 0uL ? 0 : 18;
    }
    /* Every leaf destructor throws: all 64 leaves are released once, and the last exception
       thrown (element 0, code 1) propagates from every delivery, as for an ordinary call. */
    testResourceFaultStorm() : int {
        empty : Argument[0]{};
        drops = 0; winner : int = 0;
        try { faultsResult(); return 1; }
        catch (error : ProbeError&) { winner = error.getCode(); }
        if (winner != 1 || drops != 64) return 2;
        drops = 0;
        try { find("faultsResult").invokeArgs(empty); return 3; }
        catch (error : ProbeError&) { if (error.getCode() != winner) return 4; }
        if (drops != 64) return 5;
        drops = 0;
        try { find("faultsResult").invokeAs<Fault[64]>(empty); return 6; }
        catch (error : ProbeError&) { if (error.getCode() != winner) return 7; }
        if (drops != 64) return 8;
        observer : ResourceArrayObserver; observer.mode = 0;
        drops = 0;
        try { find("faultsResult").invokeWithResultArgs(observer, empty); return 9; }
        catch (error : ProbeError&) { if (error.getCode() != winner) return 10; }
        if (!observer.ok || drops != 64) return 11;
        return k_invocation_live_frames() == 0uL ? 0 : 12;
    }
    /* One round of the throwing-extent proof for a target whose every leaf destructor throws:
       all leaves are released, and the last exception thrown (element 0, code 1) propagates
       from the discard and the observer deliveries. */
    stormRound(function : const Function&, count : int) : int {
        empty : Argument[0]{};
        observer : ResourceArrayObserver; observer.mode = 0;
        drops = 0;
        try { function.invokeArgs(empty); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 1) return 2; }
        if (drops != count) return 3;
        drops = 0;
        try { function.invokeWithResultArgs(observer, empty); return 4; }
        catch (error : ProbeError&) { if (error.getCode() != 1) return 5; }
        if (!observer.ok || drops != count) return 6;
        return k_invocation_live_frames() == 0uL ? 0 : 7;
    }
    /* Same stack footprint as the huge round with a single leaf: the growth baseline. */
    testResourceStormBaseline() : int {
        drops = 0;
        try { oneFaultResult(); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 1) return 2; }
        if (drops != 1) return 3;
        return stormRound(find("oneFaultResult"), 1);
    }
    /* 4096 throwing leaves, ordinary call first, then every delivery: run on a bounded stack, a
       release recursing once per throwing leaf cannot complete. */
    testResourceHugeStorm() : int {
        drops = 0;
        try { hugeFaultsResult(); return 1; }
        catch (error : ProbeError&) { if (error.getCode() != 1) return 2; }
        if (drops != 4096) return 3;
        return stormRound(find("hugeFaultsResult"), 4096);
    }
    /* The disposal resources do not depend on the extent: a 4096 extent needs the allocations of
       a 2 extent, and still releases every leaf. */
    testResourceAllocationHuge() : int {
        empty : Argument[0]{};
        small : int = resourceSweep(find("resourceArrayResult"));
        huge : int = resourceSweep(find("hugeNontrivialResult"));
        if (small < 2 || huge != small) return 1;
        drops = 0;
        find("hugeNontrivialResult").invokeArgs(empty);
        if (drops != 4096) return 2;
        return k_invocation_live_frames() == 0uL ? 0 : 3;
    }
    /* A destructor-only struct is zero-sized, so every leaf shares the data address and only the
       stored count proves that each destructor ran. The drop counter observes each call. */
    testZeroSizedResourceLeaves() : int {
        empty : Argument[0]{};
        returned : const rtti::Type? = find("resourceArrayResult").getReturnType();
        if (returned == null || returned->getKind() != rtti::TypeKind::SIZED_ARRAY
            || returned->getElement() == null || !returned->getElement()->hasLayout()
            || returned->getElement()->getSize() != 0uL) return 1;
        drops = 0;
        resourceArrayResult();
        ordinaryDrops : int = drops;
        if (ordinaryDrops != 2) return 2;
        drops = 0;
        find("resourceArrayResult").invokeArgs(empty);
        if (drops != ordinaryDrops) return 3;
        drops = 0;
        {
            ordinaryHeld : Nontrivial[2];
            ordinaryHeld = resourceArrayResult();
        }
        shapeDrops : int = drops;
        drops = 0;
        {
            typed : Nontrivial[2];
            typed = find("resourceArrayResult").invokeAs<Nontrivial[2]>(empty);
        }
        if (drops != shapeDrops) return 4;
        observer : ResourceArrayObserver;
        drops = 0;
        find("resourceArrayResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || observer.dropsDuring != 0 || drops != ordinaryDrops) return 5;
        return k_invocation_live_frames() == 0uL ? 0 : 6;
    }
    /* Ordinary reference: a pending 99 unwinds through a finally block that discards the same call-result
       array, so its leaf destructors run under the ordinary full-expression cleanup (last throw wins).
       The array is constructed inside the finally block, so this compares the destructor policy only; the
       observer rounds below separately cover a result that is alive before the observer throws. */
    ordinaryFinallyDiscard() : int {
        code : int = 0;
        try {
            try { throw ProbeError(99); }
            finally { cellsResult(); }
        } catch (error : ProbeError&) { code = error.getCode(); }
        return code;
    }
    ordinaryUnwindRound(expected : int) : int {
        drops = 0; trail = 0;
        ordinary : int = ordinaryFinallyDiscard();
        if (ordinary != expected || drops != 3 || trail != 321) return 1;
        if (failId != -1 || failHigh != -1 || failLow != -1) return 2;
        return 0;
    }
    testResourceCellFaultDuringUnwind() : int {
        empty : Argument[0]{};
        observer : ResourceArrayObserver; observer.mode = 1; observer.fail = true;
        code : int = 0;
        failId = 2;
        if (ordinaryUnwindRound(96) != 0) return 1;
        failId = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeWithResultArgs(observer, empty); return 2; }
        catch (error : ProbeError&) { code = error.getCode(); }
        if (code != 96 || !observer.entered || failId != -1 || drops != 3 || trail != 321) return 3;
        if (k_invocation_live_frames() != 0uL) return 4;
        failHigh = 3; failLow = 2;
        if (ordinaryUnwindRound(92) != 0) return 5;
        failHigh = 3; failLow = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeWithResultArgs(observer, empty); return 6; }
        catch (error : ProbeError&) { code = error.getCode(); }
        if (code != 92 || failHigh != -1 || failLow != -1 || drops != 3 || trail != 321) return 7;
        if (k_invocation_live_frames() != 0uL) return 8;
        failId = 1; failHigh = 3; failLow = 2;
        if (ordinaryUnwindRound(96) != 0) return 9;
        failId = 1; failHigh = 3; failLow = 2; drops = 0; trail = 0;
        try { find("cellsResult").invokeWithResultArgs(observer, empty); return 10; }
        catch (error : ProbeError&) { code = error.getCode(); }
        if (code != 96 || failId != -1 || failHigh != -1 || failLow != -1) return 11;
        if (drops != 3 || trail != 321) return 12;
        return k_invocation_live_frames() == 0uL ? 0 : 13;
    }
    testResourceSlots() : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = find("slotsPartialResult").validateArgs(empty);
        if (!report.isValid()) return 1000 + (int) report.getReason() * 100 + (int) report.getDetail();
        drops = 0; trail = 0;
        slotsPartialResult();
        ordinaryDrops : int = drops; ordinaryTrail : int = trail;
        if (trail % 10 != 4 || ordinaryDrops < 1) return 1;
        drops = 0; trail = 0;
        find("slotsPartialResult").invokeArgs(empty);
        if (drops != ordinaryDrops || trail != ordinaryTrail) return 2;
        drops = 0; trail = 0;
        shapeStatement : int = 0; shapeDrops : int = 0; shapeTrail : int = 0;
        shapeSize : unsigned int = 0u; shapeFirst : int = 0; shapeSecond : int = 0;
        {
            ordinaryHeld : Slot[3];
            ordinaryHeld = slotsPartialResult();
            shapeStatement = drops;
            shapeSize = ordinaryHeld.size; shapeFirst = ordinaryHeld[0].id; shapeSecond = ordinaryHeld[1].id;
        }
        shapeDrops = drops; shapeTrail = trail;
        drops = 0; trail = 0;
        {
            typed : Slot[3];
            typed = find("slotsPartialResult").invokeAs<Slot[3]>(empty);
            // A preconstructed destination keeps its full live prefix; only the stored prefix is assigned.
            if (typed.size != shapeSize || typed[0].id != shapeFirst || typed[1].id != shapeSecond
                || shapeSize != 3u || shapeFirst != 4) return 3;
            if (drops != shapeStatement) return 40;
        }
        if (drops != shapeDrops || trail != shapeTrail) return 4;
        observer : ResourceArrayObserver; observer.mode = 2;
        drops = 0; trail = 0;
        find("slotsPartialResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || drops != ordinaryDrops || trail != ordinaryTrail) return 5;
        // An empty live prefix: the callee drained its result into a local sink, so a discarded call
        // releases the three replaced default slots (id 0) and then the three drained leaves (6 and 321).
        drops = 0; trail = 0;
        emptySlotsResult();
        emptyDrops : int = drops; emptyTrail : int = trail;
        if (emptyDrops != 6 || emptyTrail != 321) return 7;
        drops = 0; trail = 0;
        find("emptySlotsResult").invokeArgs(empty);
        if (drops != emptyDrops || trail != emptyTrail) return 8;
        drops = 0; trail = 0;
        emptyStatement : int = 0; emptyShapeDrops : int = 0; emptyShapeTrail : int = 0;
        emptyShapeSize : unsigned int = 0u;
        {
            ordinaryDrained : Slot[3];
            ordinaryDrained = emptySlotsResult();
            emptyStatement = drops;
            emptyShapeSize = ordinaryDrained.size;
        }
        emptyShapeDrops = drops; emptyShapeTrail = trail;
        drops = 0; trail = 0;
        {
            drained : Slot[3];
            drained = find("emptySlotsResult").invokeAs<Slot[3]>(empty);
            if (drained.size != emptyShapeSize || emptyShapeSize != 3u || drops != emptyStatement) return 9;
        }
        if (drops != emptyShapeDrops || trail != emptyShapeTrail) return 10;
        observer.mode = 8; drops = 0; trail = 0;
        find("emptySlotsResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || drops != emptyDrops || trail != emptyTrail) return 11;
        return k_invocation_live_frames() == 0uL ? 0 : 6;
    }
    testResourceOwners() : int {
        empty : Argument[0]{};
        invalid : int = resourceInvalid(find("ownersResult")) + resourceInvalid(find("ownersPartialResult"))
            + resourceInvalid(find("primitiveOwnersResult")) + resourceInvalid(find("classOwnersResult"))
            + resourceInvalid(find("boomOwnersResult"));
        if (invalid != 0) return 1000 + invalid;
        drops = 0; lastDropped = 0;
        ownersResult();
        if (drops != 2 || lastDropped != 10) return 1;
        drops = 0; lastDropped = 0;
        find("ownersResult").invokeArgs(empty);
        if (drops != 2 || lastDropped != 10) return 2;
        drops = 0; lastDropped = 0;
        find("ownersResult").invokeAs<Tracked![2]>(empty);
        if (drops != 2 || lastDropped != 10) return 3;
        drops = 0;
        {
            held : Tracked![2];
            held = find("ownersResult").invokeAs<Tracked![2]>(empty);
            if (held.size != 2u || held[0]->id != 10 || held[1]->id != 11 || drops != 0) return 4;
        }
        if (drops != 2) return 5;
        observer : ResourceArrayObserver; observer.mode = 3;
        drops = 0; lastDropped = 0;
        find("ownersResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || observer.dropsDuring != 0 || drops != 2 || lastDropped != 10) return 6;
        observer.fail = true; drops = 0;
        try { find("ownersResult").invokeWithResultArgs(observer, empty); return 7; }
        catch (error : ProbeError&) { if (error.getCode() != 99) return 8; }
        if (drops != 2) return 9;
        drops = 0; lastDropped = 0;
        ownersPartialResult();
        ordinaryDrops : int = drops;
        if (lastDropped != 43 || ordinaryDrops < 1) return 10;
        shapeSize : unsigned int = 0u; shapeFirst : int = 0;
        {
            ordinaryHeld : Tracked![3];
            ordinaryHeld = ownersPartialResult();
            shapeSize = ordinaryHeld.size; shapeFirst = ordinaryHeld[0]->id;
        }
        drops = 0; lastDropped = 0;
        find("ownersPartialResult").invokeArgs(empty);
        if (drops != ordinaryDrops || lastDropped != 43) return 11;
        drops = 0; lastDropped = 0;
        {
            partial : Tracked![3];
            partial = find("ownersPartialResult").invokeAs<Tracked![3]>(empty);
            // A preconstructed destination keeps its full live prefix; only the stored prefix is assigned.
            if (partial.size != shapeSize || partial[0]->id != shapeFirst
                || shapeSize != 3u || shapeFirst != 43) return 12;
        }
        if (drops != ordinaryDrops || lastDropped != 43) return 13;
        observer.fail = false; observer.mode = 4; drops = 0;
        find("ownersPartialResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || drops != ordinaryDrops) return 14;
        observer.mode = 5;
        find("primitiveOwnersResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok) return 15;
        find("primitiveOwnersResult").invokeArgs(empty);
        find("primitiveOwnersResult").invokeAs<int![2]>(empty);
        drops = 0; lastDropped = 0;
        classOwnersResult();
        classDrops : int = drops;
        if (classDrops != 2 || lastDropped != 900) return 16;
        drops = 0; lastDropped = 0;
        find("classOwnersResult").invokeArgs(empty);
        if (drops != classDrops || lastDropped != 900) return 17;
        drops = 0;
        find("classOwnersResult").invokeAs<OwnMulti![2]>(empty);
        if (drops != classDrops) return 18;
        boomArmed = true; drops = 0;
        try { boomOwnersResult(); return 19; }
        catch (error : ProbeError&) { if (error.getCode() != 2) return 20; }
        boomDrops : int = drops;
        if (boomArmed || boomDrops != 2) return 21;
        boomArmed = true; drops = 0;
        try { find("boomOwnersResult").invokeArgs(empty); return 22; }
        catch (error : ProbeError&) { if (error.getCode() != 2) return 23; }
        if (boomArmed || drops != boomDrops) return 24;
        boomArmed = true; drops = 0;
        try { find("boomOwnersResult").invokeAs<Boom![2]>(empty); return 25; }
        catch (error : ProbeError&) { if (error.getCode() != 2) return 26; }
        if (boomArmed || drops != boomDrops) return 27;
        code : int = 41; args : Argument[1]{Argument::capture(code)};
        drops = 0;
        try { ownersThrowing(code); return 28; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 29; }
        localDrops : int = drops;
        drops = 0;
        try { find("ownersThrowing").invokeAs<Tracked![2]>(args); return 30; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 31; }
        if (drops != localDrops) return 32;
        return k_invocation_live_frames() == 0uL ? 0 : 33;
    }
    testResourceOwnerAssign() : int {
        empty : Argument[0]{};
        ordinaryStatement : int = 0;
        drops = 0; lastDropped = 0;
        {
            held : Tracked![2]{new Tracked(1), new Tracked(2)};
            held = ownersResult();
            ordinaryStatement = drops;
            if (held.size != 2u || held[0]->id != 10 || held[1]->id != 11) return 1;
        }
        ordinaryDrops : int = drops;
        if (ordinaryStatement != 2 || ordinaryDrops != 4 || lastDropped != 10) return 2;
        drops = 0; lastDropped = 0;
        {
            held : Tracked![2]{new Tracked(1), new Tracked(2)};
            held = find("ownersResult").invokeAs<Tracked![2]>(empty);
            if (drops != ordinaryStatement) return 3;
            if (held.size != 2u || held[0]->id != 10 || held[1]->id != 11) return 4;
        }
        if (drops != ordinaryDrops || lastDropped != 10) return 5;
        return k_invocation_live_frames() == 0uL ? 0 : 6;
    }
    testResourceNested() : int {
        empty : Argument[0]{};
        invalid : int = resourceInvalid(find("cellGridResult")) + resourceInvalid(find("ownerGridResult"));
        if (invalid != 0) return 1000 + invalid;
        drops = 0; trail = 0;
        cellGridResult();
        ordinaryDrops : int = drops; ordinaryTrail : int = trail;
        if (ordinaryDrops != 4 || ordinaryTrail != 4321) return 1;
        drops = 0; trail = 0;
        find("cellGridResult").invokeArgs(empty);
        if (drops != ordinaryDrops || trail != ordinaryTrail) return 2;
        drops = 0; trail = 0;
        shapeStatement : int = 0; shapeDrops : int = 0; shapeTrail : int = 0;
        {
            ordinaryHeld : Cell[2][2];
            ordinaryHeld = cellGridResult();
            shapeStatement = drops;
        }
        shapeDrops = drops; shapeTrail = trail;
        drops = 0; trail = 0;
        {
            typed : Cell[2][2];
            typed = find("cellGridResult").invokeAs<Cell[2][2]>(empty);
            if (typed.size != 2u || typed[1].size != 2u || typed[1][1].id != 4) return 3;
            if (drops != shapeStatement) return 40;
        }
        if (drops != shapeDrops || trail != shapeTrail) return 4;
        observer : ResourceArrayObserver; observer.mode = 6;
        drops = 0; trail = 0;
        find("cellGridResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || drops != ordinaryDrops || trail != ordinaryTrail) return 5;
        failId = 2; drops = 0; trail = 0;
        try { cellGridResult(); return 6; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 7; }
        throwDrops : int = drops; throwTrail : int = trail;
        if (throwDrops != 4 || throwTrail != 4321) return 8;
        failId = 2; drops = 0; trail = 0;
        try { find("cellGridResult").invokeArgs(empty); return 9; }
        catch (error : ProbeError&) { if (error.getCode() != 96) return 10; }
        if (drops != throwDrops || trail != throwTrail) return 11;
        drops = 0; lastDropped = 0;
        ownerGridResult();
        ownerDrops : int = drops;
        if (ownerDrops != 4 || lastDropped != 10) return 12;
        drops = 0; lastDropped = 0;
        find("ownerGridResult").invokeArgs(empty);
        if (drops != ownerDrops || lastDropped != 10) return 13;
        observer.mode = 7; drops = 0;
        find("ownerGridResult").invokeWithResultArgs(observer, empty);
        if (!observer.ok || drops != ownerDrops) return 14;
        drops = 0;
        find("ownerGridResult").invokeAs<Tracked![2][2]>(empty);
        if (drops != ownerDrops) return 15;
        return k_invocation_live_frames() == 0uL ? 0 : 16;
    }
    testResourceAllocation() : int {
        empty : Argument[0]{};
        small : int = resourceSweep(find("resourceArrayResult"));
        large : int = resourceSweep(find("bigResourceResult"));
        cells : int = resourceSweep(find("cellsResult"));
        owners : int = resourceSweep(find("ownersResult"));
        if (small < 2 || cells < 2 || owners < 2) return 1;
        if (large != small) return 2;
        drops = 0;
        find("bigResourceResult").invokeArgs(empty);
        if (drops != 128) return 3;
        return k_invocation_live_frames() == 0uL ? 0 : 4;
    }
    resourceInvalid(function : const Function&) : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = function.validateArgs(empty);
        return report.isValid() ? 0 : 1000 + (int) report.getReason() * 100 + (int) report.getDetail();
    }
    testPlainRefusals() : int {
        empty : Argument[0]{};
        before : int = calls;
        dropsBefore : int = drops;
        if (find("unionArrayResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_ARRAY_RESULT) return 1;
        if (find("resourceUnionResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT) return 2;
        if (find("pointerUnionResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT) return 3;
        if (find("callableUnionResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_NONTRIVIAL_RESULT) return 4;
        try { find("unionArrayResult").invokeArgs(empty); return 5; }
        catch (error : rtti::InvocationError&) { }
        try { find("resourceUnionResult").invokeArgs(empty); return 6; }
        catch (error : rtti::InvocationError&) { }
        if (find("callableResult").validateArgs(empty).getDetail()
            != rtti::InvocationDetail::INCOMPLETE_S4_CALLABLE_RESULT) return 7;
        if (calls != before || drops != dropsBefore || k_invocation_live_frames() != 0uL) return 8;
        return 0;
    }
    phaseDescriptor(function : const Function&) : int {
        empty : Argument[0]{};
        report : rtti::InvocationValidation = function.validateArgs(empty);
        return (int) report.getDetail();
    }
    switchLoopRoute(limit : int) : int {
        ++calls;
        sum : int = 0; i : int = 0;
        while (i < limit) {
            switch (i % 3) {
                case 0: sum = sum + 1; break;
                case 1: ++i; continue;
                default: if (i > 6) return sum * 100;
            }
            ++i;
        }
        return sum;
    }
    class Router {
        public bias : int = 1000;
        public Router() {}
        public route(selector : int) : int {
            ++calls;
            switch (selector) {
                case 1: return bias + 1;
                case 2: {
                    i : int = 0;
                    while (i < 3) {
                        switch (i) { case 1: return bias + 20 + i; default: break; }
                        ++i;
                    }
                    return bias;
                }
                default: break;
            }
            return -bias;
        }
    }
    template<typename T>
    switchTemplateRoute(seed : T, limit : int) : T {
        ++calls;
        sum : T = seed; i : int = 0;
        while (i < limit) {
            switch (i % 2) {
                case 0: sum = sum + seed; break;
                default: if (i > 3) return sum;
            }
            ++i;
        }
        return sum;
    }
    template<typename T>
    class Accumulator {
        public base : T = 7;
        public Accumulator() {}
        public fold(limit : int) : T {
            ++calls;
            total : T = base; i : int = 0;
            while (i < limit) {
                switch (i) {
                    case 1: ++i; continue;
                    case 2: return total + base;
                    default: total = total + base;
                }
                ++i;
            }
            return total;
        }
    }
    testSwitchBodies() : int {
        limit5 : int = 5; limit10 : int = 10; limit0 : int = 0;
        args5 : Argument[1]{Argument::capture(limit5)};
        args10 : Argument[1]{Argument::capture(limit10)};
        args0 : Argument[1]{Argument::capture(limit0)};
        function : const Function& = find("switchLoopRoute");
        before : int = calls;
        if (switchLoopRoute(5) != 2 || function.invokeAs<int>(args5) != 2) return 1;
        if (switchLoopRoute(10) != 300 || function.invokeAs<int>(args10) != 300) return 2;
        if (switchLoopRoute(0) != 0 || function.invokeAs<int>(args0) != 0) return 3;
        if (calls != before + 6) return 4;
        router : Router;
        receiver : Argument = Argument::capture(router);
        method : const Function& = lookup(router.getClass().getFunctions(), "route");
        one : int = 1; two : int = 2; three : int = 3;
        args1 : Argument[1]{Argument::capture(one)};
        args2 : Argument[1]{Argument::capture(two)};
        args3 : Argument[1]{Argument::capture(three)};
        if (router.route(1) != 1001 || method.invokeOnAs<int>(receiver, args1) != 1001) return 5;
        if (router.route(2) != 1021 || method.invokeOnAs<int>(receiver, args2) != 1021) return 6;
        if (router.route(3) != -1000 || method.invokeOnAs<int>(receiver, args3) != -1000) return 7;
        if (calls != before + 12 || k_invocation_live_frames() != 0uL) return 8;
        return 0;
    }
    testSwitchTemplates() : int {
        before : int = calls;
        // Concrete function template instances are not part of Unit.getFunctions(): only
        // the dependent recipe is. The free instance is therefore checked directly, and the
        // reflective path goes through the instantiated class, whose method descriptors exist.
        if (switchTemplateRoute<int>(10, 6) != 40) return 1;
        if (switchTemplateRoute<int>(10, 3) != 30) return 2;
        accumulator : Accumulator<int>;
        receiver : Argument = Argument::capture(accumulator);
        method : const Function& = lookup(accumulator.getClass().getFunctions(), "fold");
        four : int = 4; one : int = 1;
        foldFour : Argument[1]{Argument::capture(four)};
        foldOne : Argument[1]{Argument::capture(one)};
        if (accumulator.fold(4) != 21 || method.invokeOnAs<int>(receiver, foldFour) != 21) return 3;
        if (accumulator.fold(1) != 14 || method.invokeOnAs<int>(receiver, foldOne) != 14) return 4;
        if (calls != before + 6 || k_invocation_live_frames() != 0uL) return 5;
        return 0;
    }
    switchOwnedReturn(function : const Function&, args : const Argument[]&) : int {
        switch (function.invokeAs<Tracked!>(args)) {
            case Tracked*: if (drops != 0) return -1; return 5;
            default: return 6;
        }
        return 7;
    }
    switchOwnedReturnOrdinary(value : int) : int {
        switch (ownedTrackedResult(value)) {
            case Tracked*: if (drops != 0) return -1; return 5;
            default: return 6;
        }
        return 7;
    }
    switchOwnedThrow(function : const Function&, args : const Argument[]&) : int {
        switch (function.invokeAs<Tracked!>(args)) {
            case Tracked*: if (drops != 0) return -1; throw ProbeError(41);
            default: return 6;
        }
        return 7;
    }
    switchOwnedThrowOrdinary(value : int) : int {
        switch (ownedTrackedResult(value)) {
            case Tracked*: if (drops != 0) return -1; throw ProbeError(41);
            default: return 6;
        }
        return 7;
    }
    switchOwnedLoop(function : const Function&, args : const Argument[]&) : int {
        i : int = 0; seen : int = 0;
        while (i < 3) {
            switch (function.invokeAs<Tracked!>(args)) {
                case Tracked*: if (drops != i) return -1 - i; ++seen; ++i; continue;
                default: return 90;
            }
        }
        return seen;
    }
    switchOwnedLoopOrdinary(value : int) : int {
        i : int = 0; seen : int = 0;
        while (i < 3) {
            switch (ownedTrackedResult(value)) {
                case Tracked*: if (drops != i) return -1 - i; ++seen; ++i; continue;
                default: return 90;
            }
        }
        return seen;
    }
    switchOwnedHeader(function : const Function&, args : const Argument[]&) : int {
        switch (held : Tracked! = function.invokeAs<Tracked!>(args); held.id) {
            case 81: if (drops != 0) return -1; break;
            default: return 6;
        }
        if (drops != 1 || lastDropped != 81) return -2;
        return 5;
    }
    switchOwnedHeaderOrdinary(value : int) : int {
        switch (held : Tracked! = ownedTrackedResult(value); held.id) {
            case 81: if (drops != 0) return -1; break;
            default: return 6;
        }
        if (drops != 1 || lastDropped != 81) return -2;
        return 5;
    }
    testOwnedSwitchSelectors() : int {
        value : int = 81; args : Argument[1]{Argument::capture(value)};
        function : const Function& = find("ownedTrackedResult");
        drops = 0; lastDropped = 0;
        if (switchOwnedReturnOrdinary(81) != 5 || drops != 1 || lastDropped != 81) return 1;
        drops = 0; lastDropped = 0;
        if (switchOwnedReturn(function, args) != 5 || drops != 1 || lastDropped != 81) return 2;
        drops = 0; lastDropped = 0;
        try { switchOwnedThrowOrdinary(81); return 3; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 4; }
        if (drops != 1 || lastDropped != 81) return 5;
        drops = 0; lastDropped = 0;
        try { switchOwnedThrow(function, args); return 6; }
        catch (error : ProbeError&) { if (error.getCode() != 41) return 7; }
        if (drops != 1 || lastDropped != 81) return 8;
        drops = 0;
        if (switchOwnedLoopOrdinary(81) != 3 || drops != 3) return 9;
        drops = 0;
        if (switchOwnedLoop(function, args) != 3 || drops != 3) return 10;
        drops = 0; lastDropped = 0;
        if (switchOwnedHeaderOrdinary(81) != 5) return 11;
        if (drops != 1 || lastDropped != 81) return 12;
        drops = 0; lastDropped = 0;
        if (switchOwnedHeader(function, args) != 5) return 13;
        if (drops != 1 || lastDropped != 81) return 14;
        if (k_invocation_live_frames() != 0uL) return 15;
        return 0;
    }
)K";

llvm::Constant* record(llvm::Constant* pointer);
llvm::Constant* field(llvm::Constant* value, unsigned index);
void mirror(const llvm::DataLayout& layout, const llvm::Constant* value,
            size_t size, std::initializer_list<size_t> offsets);

struct Fixture {
    std::shared_ptr<k::compiler> compiler;
    std::unique_ptr<k::model::gen::jit> jit;
    const void* unitAddress = nullptr;
    size_t unitFunctionsOffset = 0, arrayDataOffset = 0, abstractFunctionsOffset = 0;
    size_t descriptorSize = 0, signatureSize = 0;
    uint64_t zeroOrdinal = 0;
    std::array<size_t, 9> functionOffsets{};
    std::array<size_t, 11> signatureOffsets{};
    std::string abstractRttiName;
    bool storageInvoke = false, storageDeclarationsOnly = true, dataOnly = true;
    bool nativeSignatureMirror = false, nativeValueMirror = false;
    Fixture() : compiler(compile_model_with_stdlib(source)) {
        REQUIRE(compiler);
        auto& module = compiler->get_context_for_test()->module();
        REQUIRE_FALSE(llvm::verifyModule(module, &llvm::errs()));
        const auto& layout = module.getDataLayout();
        auto unit_name = k::model::mangler::mangle_rtti_unit(compiler->get_unit()->get_unit_name());
        auto* unit_ir = module.getNamedGlobal(unit_name);
        REQUIRE(unit_ir);
        auto* unit_value = unit_ir->getInitializer();
        unitFunctionsOffset = layout.getStructLayout(
            llvm::cast<llvm::StructType>(unit_value->getType()))->getElementOffset(4);
        auto* pointers = record(field(unit_value, 4));
        arrayDataOffset = layout.getStructLayout(
            llvm::cast<llvm::StructType>(pointers->getType()))->getElementOffset(1);
        auto zero = compiler->get_unit()->get_root_namespace()->get_function("zero");
        REQUIRE(zero);
        auto* zero_ir = module.getNamedGlobal(k::model::mangler::mangle_rtti_function(zero->get_name()));
        REQUIRE(zero_ir);
        auto* elements = field(pointers, 1);
        uint64_t count = elements->getType()->getArrayNumElements();
        zeroOrdinal = count;
        for (uint64_t index = 0; index < count; ++index)
            if (field(elements, index)->stripPointerCastsAndAliases() == zero_ir) zeroOrdinal = index;
        REQUIRE(zeroOrdinal < count);
        auto* function_value = zero_ir->getInitializer();
        auto* function_layout = layout.getStructLayout(llvm::cast<llvm::StructType>(function_value->getType()));
        descriptorSize = layout.getTypeAllocSize(function_value->getType()).getFixedValue();
        for (unsigned i = 0; i < functionOffsets.size(); ++i)
            functionOffsets[i] = function_layout->getElementOffset(i);
        auto* signature_value = record(field(function_value, 8));
        auto* signature_layout = layout.getStructLayout(llvm::cast<llvm::StructType>(signature_value->getType()));
        signatureSize = layout.getTypeAllocSize(signature_value->getType()).getFixedValue();
        for (unsigned i = 0; i < signatureOffsets.size(); ++i)
            signatureOffsets[i] = signature_layout->getElementOffset(i);
        auto abstract = find_klass(compiler, "Abstract");
        REQUIRE(abstract);
        abstractRttiName = k::model::mangler::mangle_rtti(abstract->get_name());
        auto* abstract_value = record(abstract->get_vtable()->llvm_rtti_global);
        abstractFunctionsOffset = layout.getStructLayout(
            llvm::cast<llvm::StructType>(abstract_value->getType()))->getElementOffset(12);
        auto nominal = find_klass(compiler, "Service");
        REQUIRE(nominal);
        mirror(layout, record(nominal->get_vtable()->llvm_rtti_global), sizeof(KInvocationNominal),
            {offsetof(KInvocationNominal, primary_vptr), offsetof(KInvocationNominal, aggregate_vptr),
             offsetof(KInvocationNominal, type_info_vptr), offsetof(KInvocationNominal, object_vptr),
             offsetof(KInvocationNominal, name), offsetof(KInvocationNominal, full_name),
             offsetof(KInvocationNominal, bases), offsetof(KInvocationNominal, nested),
             offsetof(KInvocationNominal, enclosing), offsetof(KInvocationNominal, flags),
             offsetof(KInvocationNominal, annotations), offsetof(KInvocationNominal, cast_map),
             offsetof(KInvocationNominal, functions), offsetof(KInvocationNominal, constructors),
             offsetof(KInvocationNominal, semantic)});
        for (const auto& global : module.globals()) {
            if (!global.hasInitializer()) continue;
            if (global.getName().starts_with("__k_rtti_native_signature")) {
                mirror(layout, global.getInitializer(), sizeof(KInvocationNativeSignature),
                    {offsetof(KInvocationNativeSignature, revision), offsetof(KInvocationNativeSignature, convention),
                     offsetof(KInvocationNativeSignature, target), offsetof(KInvocationNativeSignature, layout),
                     offsetof(KInvocationNativeSignature, result), offsetof(KInvocationNativeSignature, arguments),
                     offsetof(KInvocationNativeSignature, result_index), offsetof(KInvocationNativeSignature, receiver_index),
                     offsetof(KInvocationNativeSignature, result_size), offsetof(KInvocationNativeSignature, result_alignment),
                     offsetof(KInvocationNativeSignature, flags), offsetof(KInvocationNativeSignature, body_receiver_index)});
                nativeSignatureMirror = true;
            } else if (global.getName().starts_with("__k_rtti_native_value")) {
                mirror(layout, global.getInitializer(), sizeof(KInvocationNativeValue),
                    {offsetof(KInvocationNativeValue, kind), offsetof(KInvocationNativeValue, bits),
                     offsetof(KInvocationNativeValue, size), offsetof(KInvocationNativeValue, alignment),
                     offsetof(KInvocationNativeValue, semantic), offsetof(KInvocationNativeValue, logical),
                     offsetof(KInvocationNativeValue, flags), offsetof(KInvocationNativeValue, pointee_size),
                     offsetof(KInvocationNativeValue, pointee_alignment), offsetof(KInvocationNativeValue, attributes),
                     offsetof(KInvocationNativeValue, offset), offsetof(KInvocationNativeValue, fields),
                     offsetof(KInvocationNativeValue, extent)});
                nativeValueMirror = true;
            }
        }
        for (const auto& function : module) {
            if (function.getName().contains("invokeAs") || function.getName().contains("invokeOnAs"))
                storageDeclarationsOnly &= function.isDeclaration();
            dataOnly &= !function.getName().contains("ffi_closure")
                && !function.getName().contains("trampoline")
                && !function.getName().contains("reflection_invoker");
            for (const auto& block : function) {
                for (const auto& instruction : block) {
                    const auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction);
                    if (!call || !call->getCalledFunction()) continue;
                    const auto name = call->getCalledFunction()->getName();
                    if (llvm::isa<llvm::InvokeInst>(call) && name.contains("_invokeInto"))
                        storageInvoke = true;
                    dataOnly &= !name.contains("boolIdentity") && !name.contains("intIdentity")
                        && !name.contains("pairResult");
                }
            }
        }
        jit = compiler->to_jit();
        REQUIRE(jit);
        unitAddress = jit->lookup_symbol<const void*>(unit_name);
        REQUIRE(unitAddress);
        auto set_unit = jit->lookup_symbol<void(*)(const void*)>("setUnit");
        REQUIRE(set_unit);
        set_unit(unitAddress);
    }
    int run(const char* name) {
        auto function = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(function);
        return function();
    }
};
Fixture& fixture() {
    static Fixture instance;
    return instance;
}
std::set<std::string> executable_mappings() {
    std::ifstream input("/proc/self/maps");
    REQUIRE(input);
    std::set<std::string> result;
    std::string line;
    while (std::getline(input, line)) {
        auto first_space = line.find(' ');
        if (first_space != std::string::npos && line.substr(first_space + 1, 4).find('x') != std::string::npos)
            result.insert(line);
    }
    return result;
}
llvm::Constant* record(llvm::Constant* pointer) {
    auto* global = llvm::dyn_cast<llvm::GlobalVariable>(pointer->stripPointerCastsAndAliases());
    REQUIRE(global);
    REQUIRE(global->hasInitializer());
    return global->getInitializer();
}
llvm::Constant* field(llvm::Constant* value, unsigned index) {
    auto* result = value->getAggregateElement(index);
    REQUIRE(result);
    return result;
}
void mirror(const llvm::DataLayout& layout, const llvm::Constant* value,
            size_t size, std::initializer_list<size_t> offsets) {
    auto* structure = llvm::dyn_cast<llvm::StructType>(value->getType());
    REQUIRE(structure);
    REQUIRE(structure->getNumElements() == offsets.size());
    CHECK(layout.getTypeAllocSize(structure).getFixedValue() == size);
    unsigned index = 0;
    for (size_t offset : offsets) CHECK(layout.getStructLayout(structure)->getElementOffset(index++) == offset);
}

struct DescriptorCopy {
    std::vector<unsigned char> descriptor, signature;
    KInvocationNativeSignature native{};
    DescriptorCopy() {
        auto& instance = fixture();
        const void* native_pointers;
        std::memcpy(&native_pointers, static_cast<const char*>(instance.unitAddress)
            + instance.unitFunctionsOffset, sizeof(native_pointers));
        const void* native_descriptor;
        std::memcpy(&native_descriptor, static_cast<const char*>(native_pointers)
            + instance.arrayDataOffset + instance.zeroOrdinal * sizeof(void*), sizeof(native_descriptor));
        descriptor.resize(instance.descriptorSize);
        signature.resize(instance.signatureSize);
        std::memcpy(descriptor.data(), native_descriptor, descriptor.size());
        const void* native_signature;
        std::memcpy(&native_signature, descriptor.data() + instance.functionOffsets[8],
                    sizeof(native_signature));
        std::memcpy(signature.data(), native_signature, signature.size());
        const void* copied_signature = signature.data();
        std::memcpy(descriptor.data() + instance.functionOffsets[8],
                    &copied_signature, sizeof(copied_signature));
        const void* native_signature_pointer;
        std::memcpy(&native_signature_pointer, signature.data() + instance.signatureOffsets[3],
                    sizeof(native_signature_pointer));
        REQUIRE(native_signature_pointer);
        std::memcpy(&native, native_signature_pointer, sizeof(native));
        const void* native_copy = &native;
        std::memcpy(signature.data() + instance.signatureOffsets[3], &native_copy, sizeof(native_copy));
    }
    void eligibility(uint32_t code) {
        std::memcpy(signature.data() + fixture().signatureOffsets[6], &code, sizeof(code));
    }
    void visibility(uint32_t code) {
        std::memcpy(descriptor.data() + fixture().functionOffsets[5], &code, sizeof(code));
    }
};
}

TEST_CASE("K invocation: exact free and static scalar families", "[rtti-invocation][scalar]") {
    CHECK(fixture().run("testScalars") == 0);
}
TEST_CASE("K invocation: non-consuming bindings preserve original owners", "[rtti-invocation][binding]") {
    CHECK(fixture().run("testBindings") == 0);
    CHECK(fixture().run("testArrays") == 0);
}
TEST_CASE("K invocation: all source parameters remain explicit", "[rtti-invocation][arity]") {
    CHECK(fixture().run("testArity") == 0);
}
TEST_CASE("K invocation: indexed preflight never enters or consumes", "[rtti-invocation][negative]") {
    CHECK(fixture().run("testRejections") == 0);
    DescriptorCopy corrupted;
    auto driver = fixture().jit->lookup_symbol<int(*)(const void*)>("phaseDescriptor");
    REQUIRE(driver);
    const auto before = fixture().run("getCalls");
    corrupted.visibility(2);
    CHECK(driver(corrupted.descriptor.data()) == 2); // VISIBILITY.
    corrupted.visibility(0);
    corrupted.native.revision = 2;
    CHECK(driver(corrupted.descriptor.data()) == 10); // NATIVE_ABI.
    CHECK(fixture().run("getCalls") == before);
}
TEST_CASE("K invocation: receiver roles follow actual redirect providers", "[rtti-invocation][redirect]") {
    CHECK(fixture().run("testRedirects") == 0);
}
TEST_CASE("K invocation: secondary and abstract virtual declarations select actual bodies",
          "[rtti-invocation][virtual]") {
    CHECK(fixture().run("testVirtual") == 0);
    auto* native = fixture().jit->lookup_symbol<const void*>(fixture().abstractRttiName);
    REQUIRE(native);
    const void* native_functions;
    std::memcpy(&native_functions, static_cast<const char*>(native)
        + fixture().abstractFunctionsOffset, sizeof(native_functions));
    REQUIRE(native_functions);
    const void* native_descriptor;
    std::memcpy(&native_descriptor, static_cast<const char*>(native_functions)
        + fixture().arrayDataOffset, sizeof(native_descriptor));
    REQUIRE(native_descriptor);
    auto driver = fixture().jit->lookup_symbol<int(*)(const void*)>("abstractDeclaration");
    REQUIRE(driver);
    CHECK(driver(native_descriptor) == 608);
    CHECK(fixture().dataOnly);
}
TEST_CASE("K invocation: virtual diamonds and repeated bases preserve subobject identity",
          "[rtti-invocation][diamond]") {
    CHECK(fixture().run("testDiamonds") == 0);
}
TEST_CASE("K invocation: primary and nonzero secondary receivers read native fields",
          "[rtti-invocation][receiver][offsets]") {
    CHECK(fixture().run("testOffsets") == 0);
    CHECK(fixture().run("testDecodeComplete") == 0);
}
TEST_CASE("K invocation: construction and destruction phases equal the ordinary call",
          "[rtti-invocation][lifecycle][phase-virtual]") {
    auto& instance = fixture();
    const int code = instance.run("testPhaseLifecycle");
    const int refusal = instance.run("phaseFailure");
    CAPTURE(code, refusal); // refusal is reason * 1000 + detail of the first refused phase call.
    CHECK(code == 0);
    CHECK(refusal == 0);
}
TEST_CASE("K invocation: cached plans bind only fresh borrowed storage",
          "[rtti-invocation][cache][fresh-storage]") {
    auto& instance = fixture();
    REQUIRE(instance.run("testFreshStorage") == 0);
    const auto mappings = executable_mappings();
    REQUIRE(instance.run("testFreshStorage") == 0);
    CHECK(executable_mappings() == mappings);
}
TEST_CASE("K invocation: observers and exact trivial sret sinks", "[rtti-invocation][result]") {
    CHECK(fixture().run("testResults") == 0);
    CHECK(fixture().run("testWide") == 0);
    CHECK(fixture().run("testCallables") == 0);
    CHECK(fixture().run("testNontrivial") == 0);
    CHECK(fixture().run("testNontrivialUnwind") == 0);
}

TEST_CASE("K invocation: plain array and union results use the actual native body",
          "[rtti-invocation][plain-result]") {
    CHECK(fixture().run("testPlainResults") == 0);
    CHECK(fixture().run("testPlainThrows") == 0);
    CHECK(fixture().run("testPlainRefusals") == 0);
}

TEST_CASE("K invocation: resource array results match the ordinary call lifetime",
          "[rtti-invocation][resource-array-result]") {
    CHECK(fixture().run("testResourceCells") == 0);
    CHECK(fixture().run("testResourceCellAssign") == 0);
    CHECK(fixture().run("testResourceSlots") == 0);
    CHECK(fixture().run("testResourceOwners") == 0);
    CHECK(fixture().run("testResourceOwnerAssign") == 0);
}

TEST_CASE("K invocation: resource array target, destructor and observer exceptions",
          "[rtti-invocation][resource-array-result][unwind]") {
    CHECK(fixture().run("testResourceCellUnwind") == 0);
    CHECK(fixture().run("testResourceCellMultiThrow") == 0);
    CHECK(fixture().run("testResourceFaultStorm") == 0);
    CHECK(fixture().run("testResourceCellFaultDuringUnwind") == 0);
}

TEST_CASE("K invocation: resource array disposal records are prepared before entry",
          "[rtti-invocation][resource-array-result][allocation]") {
    CHECK(fixture().run("testResourceAllocation") == 0);
    CHECK(fixture().run("testZeroSizedResourceLeaves") == 0);
}

namespace {
struct StackJob { int (*function)(); int result; };
int run_on_stack(int (*function)(), size_t stack_size) {
    StackJob job{function, -1};
    pthread_attr_t attributes;
    REQUIRE(pthread_attr_init(&attributes) == 0);
    REQUIRE(pthread_attr_setstacksize(&attributes, stack_size) == 0);
    pthread_t thread;
    REQUIRE(pthread_create(&thread, &attributes, [](void* data) -> void* {
        auto* work = static_cast<StackJob*>(data);
        work->result = work->function();
        return nullptr;
    }, &job) == 0);
    REQUIRE(pthread_join(thread, nullptr) == 0);
    pthread_attr_destroy(&attributes);
    return job.result;
}
}

TEST_CASE("K invocation: a huge throwing resource array is released on a bounded stack",
          "[rtti-invocation][resource-array-result][stack]") {
    auto& instance = fixture();
    auto baseline = instance.jit->lookup_symbol<int(*)()>("testResourceStormBaseline");
    auto huge = instance.jit->lookup_symbol<int(*)()>("testResourceHugeStorm");
    REQUIRE(baseline);
    REQUIRE(huge);
    // Warm up on the full test stack so lazy compilation does not count against the bound.
    CHECK(baseline() == 0);
    CHECK(huge() == 0);
    constexpr size_t bounded_stack = 256 * 1024;
    CHECK(run_on_stack(baseline, bounded_stack) == 0);
    CHECK(run_on_stack(huge, bounded_stack) == 0);
    CHECK(instance.run("testResourceAllocationHuge") == 0);
}

TEST_CASE("K invocation: nested resource array results release every constructed leaf",
          "[rtti-invocation][resource-array-result][nested]") {
    CHECK(fixture().run("testResourceNested") == 0);
}

TEST_CASE("K invocation: nontrivial result disposal is prepared before entry",
          "[rtti-invocation][nontrivial][refusal]") {
    CHECK(fixture().run("testHiddenDestructor") == 0);
    CHECK(fixture().run("testPreEntryRefusal") == 0);
}
TEST_CASE("K invocation: owned results support discard observation and explicit take",
          "[rtti-invocation][owned-result]") {
    CHECK(fixture().run("testOwnedResults") == 0);
    CHECK(fixture().run("testOwnedThrowOperand") == 0);
    CHECK(fixture().run("testOwnedAliases") == 0);
    CHECK(fixture().run("testOwnedTypedTransfers") == 0);
    CHECK(fixture().run("testOwnedExpressionBoundaries") == 0);
    CHECK(fixture().run("testOwnedInitializerAndBranches") == 0);
    CHECK(fixture().run("testOwnedSoftFail") == 0);
    CHECK(fixture().run("testOwnedObserverDestinations") == 0);
    CHECK(fixture().run("testOwnedStructuredDestinations") == 0);
    CHECK(fixture().run("testOwnedArrayPrefix") == 0);
}
TEST_CASE("K invocation: deleting an owner result destroys it exactly once",
          "[rtti-invocation][owned-result][delete-prvalue]") {
    CHECK(fixture().run("testOwnedDeleteResults") == 0);
}
TEST_CASE("K invocation: switch and loop bodies match ordinary dispatch",
          "[rtti-invocation][switch]") {
    CHECK(fixture().run("testSwitchBodies") == 0);
}
TEST_CASE("K invocation: template instances with switch and loop bodies match ordinary dispatch",
          "[rtti-invocation][switch][template]") {
    CHECK(fixture().run("testSwitchTemplates") == 0);
}
TEST_CASE("K invocation: owner results held by switch selectors are destroyed exactly once",
          "[rtti-invocation][owned-result][switch]") {
    CHECK(fixture().run("testOwnedSwitchSelectors") == 0);
}
TEST_CASE("K invocation: owner result lifecycle preserves target and destructor exceptions",
          "[rtti-invocation][owned-result][unwind]") {
    CHECK(fixture().run("testOwnedResultUnwind") == 0);
    CHECK(fixture().run("testOwnedClassResults") == 0);
}
TEST_CASE("K invocation: owned result release resources precede target entry",
          "[rtti-invocation][owned-result][allocation]") {
    CHECK(fixture().run("testOwnedResultRefusal") == 0);
}
TEST_CASE("K invocation: original target and observer exceptions unwind production frames",
          "[rtti-invocation][unwind]") {
    CHECK(fixture().run("testThrows") == 0);
    CHECK(fixture().storageInvoke);
}
TEST_CASE("K invocation: incomplete S4 and deferred inputs fail before entry",
          "[rtti-invocation][phase]") {
    CHECK(fixture().run("testPhases") == 0);
    DescriptorCopy imported;
    imported.eligibility(9);
    auto driver = fixture().jit->lookup_symbol<int(*)(const void*)>("phaseDescriptor");
    REQUIRE(driver);
    const auto before = fixture().run("getCalls");
    CHECK(driver(imported.descriptor.data()) == 8); // PRODUCER_METADATA_REQUIRED (S6).
    imported.eligibility(6);
    CHECK(driver(imported.descriptor.data()) == 10); // Producer refused unsupported native attributes.
    CHECK(fixture().run("getCalls") == before);
}
TEST_CASE("K invocation: owner arguments are consumed only at native entry",
          "[rtti-invocation][owner]") {
    CHECK(fixture().run("testOwnerConsume") == 0);
    CHECK(fixture().run("testOwnerThrow") == 0);
    CHECK(fixture().run("testOwnerPreflight") == 0);
    CHECK(fixture().run("testOwnerAliases") == 0);
    CHECK(fixture().run("testArrayOwner") == 0);
    CHECK(fixture().run("testConstReferentOwner") == 0);
    CHECK(fixture().run("testOwnerDestructorThrow") == 0);
    CHECK(fixture().run("ownerSweep") == 0);
}
TEST_CASE("K invocation: drain permission binds without transferring ownership",
          "[rtti-invocation][drain]") {
    CHECK(fixture().run("testDrain") == 0);
    CHECK(fixture().run("testSharedDrain") == 0);
    CHECK(fixture().run("testOwnerInDrained") == 0);
}
TEST_CASE("K invocation: owner typedef parameters retain callee cleanup",
          "[rtti-invocation][owner][alias]") {
    CHECK(fixture().run("testAliasOwners") == 0);
}
TEST_CASE("K invocation: secondary class base owners destroy the complete object",
          "[rtti-invocation][owner][base]") {
    CHECK(fixture().run("testOwnerInteriorBase") == 0);
}
TEST_CASE("K invocation: projected plain struct owners drop the actual complete object",
          "[rtti-invocation][owner][view]") {
    CHECK(fixture().run("testViewProjection") == 0);
    CHECK(fixture().run("testViewThrow") == 0);
}
TEST_CASE("K invocation: escaped and chained projected owners keep their release record",
          "[rtti-invocation][owner][view][escape]") {
    CHECK(fixture().run("testViewEscape") == 0);
    CHECK(fixture().run("testViewChain") == 0);
}
TEST_CASE("K invocation: an escaped projected owner is released by K code on another thread",
          "[rtti-invocation][owner][view][escape][thread]") {
    auto& state = fixture();
    // Resolved before the worker starts: the JIT lookup is not part of the cross-thread release.
    auto release = state.jit->lookup_symbol<int(*)()>("releaseEscaped");
    REQUIRE(release);
    REQUIRE(state.run("stageEscaped") == 0);
    int result = -1;
    std::thread worker([&] { result = release(); });
    worker.join();
    CHECK(result == 0);
    CHECK(state.run("verifyEscaped") == 0);
}
TEST_CASE("K invocation: projected owner staging failures arm nothing",
          "[rtti-invocation][owner][view][allocation]") {
    CHECK(fixture().run("viewSweep") == 0);
}
TEST_CASE("K invocation: an owner slot changed before commit is refused untouched",
          "[rtti-invocation][owner][source-change]") {
    CHECK(fixture().run("testSwapRefused") == 0);
}
TEST_CASE("K invocation: canonical typed storage rejects forged declarations",
          "[rtti-invocation][intrinsic][negative]") {
    for (const std::string declaration : {
        "template<typename R> invokeAs(arguments : const Argument[]&) : R;",
        "template<typename R> static invokeAs(arguments : const Argument[]&) : R;",
        "template<typename R> const invokeAs(arguments : int) : R;",
        "template<typename R> const invokeAs(arguments : const Argument[]&) : R { return R(); }"}) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(LIBK_KDI_DIR);
        compiler->set_file_resolver(resolver);
        const auto invalid = std::string("module forged_invocation; class Forged { "
            "@annotations::Intrinsic(\"invocation.result_storage.v1\") ") + declaration + " }";
        CHECK_THROWS(compiler->parse_source("forged-invocation.k", invalid, false, false));
    }
    for (const std::string call : {"descriptor.invokeAs<int>()",
                                  "descriptor.invokeAs<int>(arguments, arguments)",
                                  "descriptor.invokeAs<int>(42)"}) {
        auto compiler = k::compiler::create();
        auto resolver = std::make_shared<k::path_lookup_file_resolver>();
        resolver->add_search_dir(LIBK_KDI_DIR);
        compiler->set_file_resolver(resolver);
        const auto invalid = "module invalid_storage; run(descriptor : const Function&) { "
            "arguments : Argument[0]{}; " + call + "; }";
        CHECK_THROWS(compiler->parse_source("invalid-storage.k", invalid, false, false));
    }
    CHECK(fixture().storageDeclarationsOnly);
}
TEST_CASE("K invocation: physical reuse has no executable growth and mirrors producer layout",
          "[rtti-invocation][cache][no-wrapper][mirror]") {
    auto& instance = fixture();
    REQUIRE(instance.run("testReuse") == 0);
    const auto mappings = executable_mappings();
    REQUIRE(instance.run("testReuse") == 0);
    CHECK(executable_mappings() == mappings);
    CHECK(instance.nativeSignatureMirror);
    CHECK(instance.nativeValueMirror);
    CHECK(instance.dataOnly);
    auto definitions = [](unsigned count) {
        std::string program = "module invocation_growth;";
        for (unsigned index = 0; index < count; ++index)
            program += "public onlyReflected" + std::to_string(index)
                + "(value : int) : int { return value; }";
        auto compiler = compile_model_with_stdlib(program);
        REQUIRE(compiler);
        auto& generated = compiler->get_context_for_test()->module();
        REQUIRE_FALSE(llvm::verifyModule(generated, &llvm::errs()));
        unsigned bodies = 0;
        for (const auto& function : generated) {
            if (!function.isDeclaration()) ++bodies;
            CHECK_FALSE(function.getName().contains("invokeAs"));
            CHECK_FALSE(function.getName().contains("reflection_invoker"));
        }
        return bodies;
    };
    CHECK(definitions(8) - definitions(4) == 4);
}
