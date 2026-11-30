# rcc v3 実装状況

## RCC continuation (2026-11-06, CWG 2815 function-reference ranking)


## RCC continuation (2026-11-06, ambiguous conversion argument diagnostics)


## RCC continuation (2026-11-05, Windows atomic test gate)


## RCC continuation (2026-11-03, trailing concept-id requires-clause)


## RCC continuation (2026-11-03, C++20 template-template argument ADL)


## RCC continuation (2026-11-03, C++20 atomic free-function constraints)


## RCC continuation (2026-11-03, dependent class-template virtual methods)


## RCC continuation (2026-11-01, array-decay overload ranking)


## RCC continuation (2026-11-01, braced argument overload viability)


## RCC continuation (2026-11-01, reference list initialization)


## RCC continuation (2026-10-31, Annex G exceptional values)


## RCC continuation (2026-10-31, verified mutable inline-parameter gate)


## RCC continuation (2026-10-30, floating math builtins)


## RCC continuation (2026-10-29, command-line include search order)


## RCC continuation (2026-10-29, C23 noreturn attribute)


## RCC continuation (2026-10-29, C23 bit-precise integers)


## RCC continuation (2026-10-29, C23 binary resource inclusion)


## RCC continuation (2026-10-28, C23 typeof type-name operands)

- [ ] Audit the remaining sequencing cases. WG14 issue 1120 is open on
  full-expression boundaries for typeof/declarator size expressions, so do
  not treat one compiler's ordering as a general conformance oracle.
  - [x] Evaluate VLA size expressions in cast type-names and semantically
    resolve their bounds before code generation. Cover a VM `typeof` expression
    whose type comes from a pointer-to-VLA cast, an independent bound in the
    enclosing declarator, and `typeof(type-name)` reused by comma declarators.
    Check each independent side effect without asserting relative order;
    generate i686/AMD64 objects and run the AMD64 RCC/GCC C2x fixtures. GCC
    reevaluates a VM `typeof` expression for multiple declarators, so that
    issue-1120 question is not used as a once-only oracle. Temporary-lifetime
    cases whose full-expression boundary remains disputed stay open.
  - [x] Make the same-declaration VLA typedef regression use independent
    counters, checking each bound is captured once without asserting the
    relative evaluation order of distinct size expressions.
  Native i686 execution now passes for the covered typedef/runtime cases.

この一覧は「CLIが存在する」ことと「言語・ABIが完成している」ことを区別する。
未完項目が残る間はC17/C++20準拠やセルフホスト完了を宣言しない。

## RCC continuation (2026-10-27, inherited-constructor target build)

- [ ] Run the resulting compiler natively on RinOS for i686 and x86_64;
  host-runner bootstrap does not establish target-OS execution.

## 実装状況の再監査 (2026-10-08)

以下はsource、regression target、check-in済みCI workflowに基づく分類であり、
標準準拠率の推定ではない。限定実装のあるsubsystemは、残る意味論・ABI coverageまで
確認しない限り完了扱いにしない。

- C17はfrontend、ABI、optimizer、host executionの広い範囲が
  `C17_REGRESSION_TARGETS`にあるが、ISO C17完全準拠を意味しない。
- C++にはclass、template/concept/lambda、exception、bounded RTTI/`dynamic_cast`、
  static initializationの実装と専用テストがある。C++20全準拠は未達で、
  modules/coroutinesおよびABI/template corner caseが残る。
- `.ro v2`、`.ra v2`、RIN v3、NDRV v3にはproduction emit/link/validation経路がある。
  PIC/GOT/PLTとlocal-exec TLSも限定modelで実装済みだが、visibility、interposition、
  TLS model、shared-library互換性は未完了。
- typed SSA、MIR、register allocation、optimization、verified object backendは
  実経路として存在する。`-fverified-backend`は明示opt-inで、未対応functionは
  legacy backendへfallbackする。aggregate/vector/exceptionやtranslation unit全体の
  coverageは未完了。
- bounded scalar inlining、LICM、loop unrolling、strength reductionは実装済み。
  一般のloop transformationとcost-aware/interprocedural optimizationは未完了であり、
  「inliningやloop optimizationが存在しない」とは分類しない。
- DWARF line/info/frame、stack location、多数のC/C++ type DIEと、nested
  lexical block内stack localのv4 location listは実装済みだが、全lifetime／
  register配置を追跡する完全なlocation list、全inline attribution、任意prologueの
  CFIは未完了。verified backendでは最適化inlineのorigin／call-site rangeを
  i686/AMD64でDWARFへ出力する経路を追加済み。
  RinOS-native i686/x86_64 self-hostは、成功済みhost stage2 reproductionとは別項目。
- `.github/workflows/ci.yml`はGCC/Clangの`test-ci`、full `test-cxx`、独立sanitizer jobを
  設定済み。workflowの存在だけでは成功を証明しないため、下記CI実行確認項目は
  成功runを記録するまで未完了のままにする。

## 1. format / toolchain contract


## 2. C17 frontend

- [ ] VLA、compound literal、designator列・brace省略・上書きを含む初期化子の完全実装
  - [x] brace省略列でbraced／文字列aggregate節を一つのsubobjectとして
       扱い、その後のscalar節を次のsubobjectへ進める。未指定長の多次元
       配列bound推論と、static／automaticの両arch実行を検証
  - [x] C17のネストしたfield／index designatorの直後に続くscalar節を、
       外側aggregateではなく指定subobject内の次のscalarへ継続。static／
       automatic初期化をlegacy／verified backendと両arch object、x64実行で検証
  - [x] chained C field/index designatorの次節が内側arrayの末尾を越える場合、
       enclosing designated struct内の次scalar memberへdepth-first継続。途中の
       array element消費も含めstatic／automatic、両backend・両archで検証
  - [x] 直接field designatorの後続scalar節がaggregate subobjectへ進む場合、
       そのsubobjectをbrace-elision順にscalar leafへ分配してから外側の次memberへ
       継続。static／automatic、legacy／verified、両archとx64実行で検証
  - [x] chained designatorの次subobject自体がarray等のaggregateの場合も、
       brace-elisionでscalar leafを埋めてから同じpath上の次subobjectへ継続。
       2次元arrayのstatic／automatic、両backend・両archとGCC実行結果を照合
- [ ] parser error recoveryとdiagnostic品質の網羅試験
  - [x] block parserの進捗保証と未知parameter/field型のNULL-safe回復
  - [x] `()`, `[]`, `{}`の深さを追跡してネスト内の誤った同期点を避け、
        C17/C++の宣言開始点と後続宣言の回復を両archでタイムアウト・
        クラッシュなしに検証
  - [x] missing terminatorでcursorがtypedef名、C++ `bool`/`char8_t`、
        `requires`等の後続宣言開始点に残った場合、そのtokenを先に消費せず
        次のparse iterationへ渡し、連続無進捗時だけ確実に同期消費する回復を
        C17/C++20の診断fixtureで検証
  - [x] malformed C++20 fixtureを`test-cxx`／`test-ci`の回帰gateへ含め、
        i686/AMD64の双方で10秒timeout、終了コード1、期待診断、診断上限未到達、
        object未生成を検証

## 3. C++20 frontend / ABI

- [ ] C++20 modules、coroutines
- [ ] **RCC-CXX-REFERENCE-BINDING-ABI-COVERAGE-01 / P2 / M** — 未完了の意味解析・temporary lifetime・target ABI受入はリポジトリrootの`TODO.md`を正本とする。
  - [x] Preserve mutable and const rvalue-reference identity when called
        `&&`/`const &&`-qualified non-template member functions return member
        fields inherited from a nonzero-offset base. Verify this adjustment,
        mutation/address identity, and rejection of the rvalue-qualified method
        on an lvalue. GCC C++20 and
        `test-cxx-function-template-references` pass i686/AMD64 generation and
        AMD64 generated-code execution.
  - [x] Do not admit an lvalue derived object for `const Base&&` by
        materializing a sliced base temporary during overload viability. Keep
        direct `const Base&` binding for derived lvalues, and prefer
        `const Base&&` for derived prvalues/xvalues. GCC C++20, RCC i686/AMD64
        generation, and AMD64 execution pass in
        `test-cxx-function-template-references`.
  - [x] Reject binding non-const lvalue references to bit-fields, including
        the selected `int&` overload, while materializing value copies for
        const lvalue references to integral and scoped-enum bit-fields. Cover
        local and static-duration lifetime extension plus const-reference
        function arguments. Preserve bit-field status through conditional and
        comma expressions, reject their non-const lvalue-reference bindings,
        and bind xvalue bit-fields to rvalue/const lvalue references through
        value copies. GCC C++20, RCC i686/AMD64 generation and AMD64 execution,
        invalid-object absence, and adjacent reference/overload suites pass in
        `test-cxx-bitfields`,
        `test-cxx-function-template-references`, and `test-cxx-overloads`.
  - [x] Preserve the referred object's address when returning a volatile scalar
        through an ordinary non-template `int&&` reference function. Scalar
        return lowering now emits the lvalue address instead of loading the
        referred value. GCC C++20 syntax checking and
        `test-cxx-function-template-references` pass; the verified backend
        emits both i686 and AMD64 objects with zero fallback, and both generated
        objects pass alias-identity and mutation checks in
        `test-verified-cxx-reference-return`.
  - [x] Reject non-template `int&` returns from prvalues and `int&&` returns
        from lvalues as hard C++ semantic errors; verify both cases, invalid
        reference initializers, and invalid ordinary calls for i686/AMD64.
  - [x] Exercise direct non-template `T&` and `T&&` function returns in the
        verified SSA backend. GCC C++20 syntax checking, fallback-free i686 and
        AMD64 `-O2` object generation, and execution of both objects verify
        returned-address identity through mutation.
  - [x] Preserve a function lvalue reference through a non-template identity
        function and call the returned function. GCC C++20 syntax checking,
        i686/AMD64 code generation, and x64 host execution pass in
        `test-cxx-function-template-references`. The full native-Windows
        `mingw32-make SHELL=cmd.exe test-cxx` aggregate also passes (exit 0,
        2026-10-27).
  - [x] Apply fixed derived-to-base adjustment to direct non-template
        lvalue-reference returns, including `const` references, after lvalue
        address generation in both backends. A multiple-inheritance fixture
        places the returned public base at a nonzero offset; the regression
        checks pointer identity, alias mutation, direct xvalue returns, and
        indirect callback returns on i686/AMD64 generated host executables.
  - [x] Parse namespace and class-scope function-pointer alias type-ids with
        reference return/parameter types, then preserve `int&`/`int&&` return
        categories through indirect calls. GCC C++20 accepts the fixture;
        `test-cxx-function-template-references` verifies i686/AMD64 objects,
        PE-i386 output, and AMD64 host execution.
  - [x] Resolve direct `obj.callback(args)` and `ptr->callback(args)` as
        indirect calls through class data members declared with function-pointer
        aliases, including inherited fields and lvalue/rvalue-reference returns.
        GCC C++20 syntax checking and `test-cxx-function-template-references`
        verify i686/AMD64 code generation, PE-i386 output, and AMD64 execution.
  - [x] Verify public implicit conversion functions returning class lvalue
        references, rvalue references, and class prvalues during class-reference
        binding, including derived-to-base adjustment and lifetime cleanup.
        Sema lowers these conversion candidates, preserves the result category,
        and applies public derived-to-base adjustment. Codegen now materializes
        a class-prvalue receiver for the generated implicit object argument.
        `test-cxx-function-template-references` passes i686/AMD64 generation,
        x64 execution, cleanup-order checks, and invalid overload diagnostics.
  - [x] Support class-prvalue reference arguments with full-expression
        temporary storage and cleanup on both target backends. Call-result and
        compound temporaries, const-lvalue/rvalue references, derived-to-base
        binding, conditional/comma arguments, statement/condition/return
        boundaries, and destructor order are covered by
        `test-cxx-function-template-references`.
  - [x] Verify automatic lifetime extension when a direct class prvalue binds
        to mutable `T&&` and `const T&&` locals. Both objects remain alive
        across a subsequent call and are destroyed exactly once at scope exit;
        GCC C++20, i686/AMD64 generation, and x64 execution pass in
        `test-cxx-function-template-references`.
  - [x] Verify nontrivial class-prvalue member-receiver lifetime and destructor
        order for both function-return and compound receivers. The regression
        checks method-before-destructor ordering and exactly-once destruction,
        generates i686/AMD64 code, and executes on x64 in
        `test-cxx-function-template-references`.
  - [x] Apply user-defined conversions when a class prvalue initializes a
        scalar directly or through a one-element scalar brace list, and destroy
        the prvalue once at the end of the full-expression. GCC C++20, RCC
        i686/AMD64 legacy output and x64 execution, and verified backend object
        generation pass in `test-cxx-prvalue-scalar-conversion-cleanup`.
  - [x] Evaluate side-effecting integer and enum values up to 64 bits,
        target-width object pointers, and float/double values once when member
        initializers and the constructor body use the parameters. GCC C++20,
        i686 assembly generation/assembly, AMD64 runtime, and verified
        i686/AMD64 object generation pass in
        `test-cxx-prvalue-scalar-conversion-cleanup`.
  - [x] Extend constructor-argument caching to values wider than 64 bits and
        expressions carrying class temporary cleanup. Preserve exactly-once
        evaluation across nested member initializers in both legacy backends.
        Side-effecting nested/fixed-array aggregates and explicit/implicit
        scalar conversions from class prvalues verify one evaluation and
        exactly-once destruction. GCC C++20, i686 and AMD64 legacy runtime
        (i686 executed under WSL), both verified targets with zero fallback,
        and adjacent constructor/conversion suites pass in
        `test-cxx-prvalue-scalar-conversion-cleanup`.
  - [x] Support static-duration reference temporaries, including initialization
        and destructor registration for namespace and block static storage.
        The implementation covers scalar and aggregate temporaries on i686 and
        AMD64, uses guarded initialization for block statics, registers
        nontrivial cleanup with `__cxa_atexit`, and emits guard-abort cleanup
        for exceptions in a protected scope. The dedicated regression passed
        i686 PE object generation and x64 host execution, checking scalar
        initialization exactly once and reverse-order exactly-once class
        destruction. The earlier `test-cxx` suite passed; after adding the
        static subobject cases, the three focused static-reference targets
        pass independently. RinOS runtime integration remains unverified.
  - [x] Run `test-cxx-static-reference-retry` under the POSIX host harness for
        both i686 and AMD64: the first block-static reference initialization
        throws and is caught, `__cxa_guard_abort` is observed exactly once, a
        later attempt succeeds, and subsequent access reuses the same object.
        The generated target code executed successfully with the test exception
        and guard runtime; RinOS runtime integration remains separate.
  - [x] Support dynamically initialized non-TLS block-scope C++ integer,
        enum, and floating scalar statics in legacy and verified backends.
        Emit a per-object guard, perform first-use initialization, register
        `__cxa_guard_abort` for exception retry, then release on success. The
        regression throws on the first attempt, catches it, retries, and checks
        exactly-once reuse against GCC. Coverage includes integer, enum,
        floating, pointer, and volatile scalars; x64 legacy and verified
        execution pass at `-O0` and `-O2`, and all twelve functions emit without
        verified-backend fallback for i686/AMD64 at both optimization levels.
        Scalar-field aggregates, class-valued fields, reference temporaries,
        and partial-subobject destruction are covered by the focused
        `test-verified-cxx-static-local-aggregate` items below.
  - [x] Support dynamically initialized function-local C++ `thread_local`
        integer and pointer scalars in legacy and verified backends. Keep each
        guard and object in TLS, register guard-abort cleanup before evaluating
        the initializer, and release only after success. GCC and RCC-generated
        x64 host code verify throw/abort/retry/reuse in two fresh pthreads;
        pointer checks confirm each thread retains its own TLS address. Legacy
        i686/AMD64 objects and verified SSA at `-O0`/`-O2` emit all TLS
        guard/value relocations and exception runtime imports without fallback.
        RinOS-target runtime integration and aggregate TLS initialization remain
        separate.
  - [x] Extend reference-initialization retry coverage to a nontrivial class
        prvalue whose constructor throws once. Verify guard abort, successful
        retry, stable reference identity, one `__cxa_atexit` registration, and
        process-exit finalization exactly once by executing generated AMD64
        code on Windows. i686 remains covered by target-object generation.
  - [x] Cover ordinary array lvalue/rvalue-reference parameters and returns,
        including xvalue casts, alias-preserving mutation, and the same
        reference category through a class-held function-pointer callback.
        GCC C++20 pedantic syntax checking, i686/AMD64 code generation, and
        AMD64 host execution pass in `test-cxx-function-template-references`.
  - [ ] Finish thread-local reference temporary acceptance. The i686/AMD64
        backends now emit per-thread owner/guard storage and register cleanup
        with `__cxa_thread_atexit`; libc start-return and `pthread_exit` paths
        run `__rin_cxa_thread_finalize` before `SYS_THREAD_EXIT`, ahead of POSIX
        TSD destructors. Host thread-exit regressions exist. Keep open until
        RinOS target execution and broader initializer/lifetime forms are
        verified.
  - [x] Verify a block-scope `static thread_local const T&` whose temporary
        constructor throws once: exception cleanup must abort the per-thread
        guard, a later access in the same thread must construct and reuse the
        reference, and thread exit must destroy the successful object once.
        `test-cxx-static-reference-temporaries-posix` checks guard-abort code
        in i686/AMD64 output and passes the x64 pthread assertions in WSL. The
        host links the production RinOS `rin_atexit_registry.inc` and
        `rin_exit_lifecycle.c`, rather than delegating TLS cleanup to libstdc++.
  - [x] Verify a block-scope `static thread_local const Base&` initialized
        through a user-defined conversion returning `Derived`. Repeated access
        performs one conversion per thread, preserves the reference and complete
        object, then destroys `Derived` before `Base` at thread exit. The
        `test-cxx-static-reference-temporaries-posix` gate passes GCC C++20
        syntax checks, i686/AMD64 generation, and x64 pthread execution against
        the RinOS TLS registry and exit lifecycle.
  - [x] Cover a namespace-scope thread-local reference temporary initialized
        by a built-in comma expression. The POSIX regression checks one left-
        operand evaluation per thread, stable repeated reference identity,
        retained per-thread value, and exactly-once reverse destruction; GCC/
        Clang C++20 syntax checks plus RCC i686/AMD64 generation and x64
        pthread execution pass in WSL.
  - [x] Extend the TLS fixture with a function-local block-scope
        `static thread_local const Base&` bound to a class prvalue. Repeated
        calls with different initializer values verify the generated per-thread
        guard path and retain the referent after the helper's block exits.
        GCC/Clang C++20 syntax checks and RCC i686/AMD64 assembly and legacy
        `.ro` generation pass; the POSIX assembly gate now checks the helper is
        present on both targets.
  - [x] Run the POSIX pthread host assertions for the new block-scope case,
        including one-time per-thread initialization despite a changed second
        argument, stable per-thread reference identity, and thread-exit cleanup
        order. `make test-cxx-static-reference-temporaries-posix` passes in WSL
        with i686/AMD64 ELF assembly and the AMD64 pthread host assertions.
        Native Windows cannot execute this ELF-TLS host target; RinOS runtime
        integration remains a separate open item.
  - [x] Cover a block-scope `thread_local const Base&` initialized by a
        conditional selecting between derived-class prvalues. GCC C++20
        pedantic syntax checking, RCC i686/AMD64 object generation, and x64
        pthread execution verify that the first branch initializes once, the
        referent survives to thread exit, and derived-before-base cleanup is
        exact without signed overflow in the test's ordering counter.
  - [x] Verify namespace-scope `thread_local const T&` bindings to direct and
        derived-to-base class prvalues: i686/AMD64 generation must emit
        `__cxa_thread_atexit`, repeated access in one thread must reuse its
        owner, distinct threads must get distinct values, and thread exit must
        destroy the complete derived object exactly once in derived-before-base
        order. `test-cxx-static-reference-temporaries-posix` passes on
        i686/AMD64 object generation and x64 pthread host execution.
  - [x] Verify a namespace-scope TLS `const Base&` initialized through a
        user-defined conversion returning a `Derived` prvalue: run the
        conversion once per thread, retain each thread's complete result, and
        destroy derived then base exactly once at thread exit. The regression
        exposed and fixed missing caller-frame planning for guarded TLS
        initializer expressions; dual-architecture generation and x64 pthread
        execution pass in `test-cxx-static-reference-temporaries-posix` and
        `make CC=gcc test-ci`.
  - [x] Verify an automatic-duration `const Base&` bound through the same
        conversion retains the complete `Derived` until scope exit and destroys
        it derived-before-base. Both target objects compile and x64 pthread
        execution checks cleanup before TLS destructors in
        `test-cxx-static-reference-temporaries-posix`.
  - [x] Extend static-duration lifetime through direct member subobjects and
        explicit derived-to-base xvalue bindings, including virtual bases and
        class-prvalue sources selected by comma/conditional expressions.
        `test-cxx-static-reference-subobjects` verifies full-object destructor
        order, exactly-once cleanup, and source-expression side effects on
        i686/AMD64 generation and x64 host execution.
  - [x] Extend static-duration reference lifetime through user-defined
        conversion functions returning class prvalues. Global and block-static
        bindings verify conversion count, retained values, stable local address,
        and reverse exactly-once destruction in
        `test-cxx-static-reference-conversions` with i686/AMD64 generation and
        x64 host execution.
  - [ ] Extend static-duration reference lifetime through
        pointer-to-member-selected data subobjects. The public non-bit-field
        data-member-pointer path covers `T C::*`, `&C::member`, `.*`/`->*`,
        lvalue/xvalue selection, assignment, null values, implicit and explicit
        non-virtual owner conversion, and application through one public virtual
        base. `test-cxx-member-pointer-data` generates i686/AMD64 objects,
        verifies all seven typed-IR functions on both targets, and executes the
        generated AMD64 program on the host. Global and block-static reference
        bindings through a side-effecting member-pointer selector applied to a
        base subobject of a derived temporary verify retained values, one-time
        selector evaluation, and derived-before-base destruction exactly once.
        Native-Windows and POSIX generated AMD64 execution plus i686/AMD64 object
        generation pass in `test-cxx-member-pointer-reference-lifetime`; the
        POSIX `test-cxx` alias now reaches its explicit recipe instead of silently
        skipping this phony target. Keep this open until the generated fixture
        runs through the booted RinOS target runtime under QEMU.
  - [x] Run the generated AMD64 fixture through RinOS's production
        `cxx_guard.inc`, `rin_atexit_registry.inc`, and
        `rin_exit_lifecycle.c` in the POSIX host harness. Verify callback order
        and exactly-once process finalization by invoking the lifecycle twice;
        `test-cxx-member-pointer-reference-lifetime` passes for i686 generation
        and AMD64 execution. Booted RinOS target runtime coverage remains a
        separate acceptance item.
  - [x] Wire the RCC++ fixture into the existing signed RinOS import-test
        service. Its C callback reports initialization success and the exact
        final destructor sequence; the existing smoke gates require both
        markers in order. The RCC++ assembly, RinOS C callback compile, combined
        ELF relocatable link, host test, and release-gate contract all pass.
  - [ ] Build the test ISO and observe both markers from the booted service in
        RinOS QEMU; this remains pending while another task owns the shared
        Meson build directory.
  - [x] Add global and block-static reference regressions where a side-effecting
        pointer-to-member selector applies a base-class member to a derived
        temporary. Verify selected values, one-time selection, stable local
        identity, and derived-before-base destruction on both host adapters.
  - [x] Extend TLS reference-temporary coverage to a derived owner whose base
        data member is selected by a side-effecting pointer-to-member function.
        `test-cxx-static-reference-temporaries-posix` verifies one selection per
        thread, stable reference identity and value, and exactly-once base and
        derived construction/destruction after pthread exit. GCC C++20 pedantic
        syntax checking, i686/AMD64 object generation, and POSIX host execution
        pass on WSL; RinOS target-runtime integration remains open.
  - [x] Add the missing POSIX test recipe and alias for
        `test-cxx-member-pointer-reference-lifetime`; ensure the existing C++20
        regression aggregate executes it instead of treating the phony name as
        an already-satisfied target.
  - [x] Complete remaining data-member-pointer conversions and contexts:
        hidden inherited data-member lookup, non-public inherited data members,
        and remaining access contexts. Unique public inherited data members now
        form pointers whose owner is the class that declared the member,
        including public virtual bases; positive generation/execution coverage
        and negative checks for private formation, ambiguous object paths, and
        ambiguous owner conversion run in `test-cxx-member-pointer-data` on
        both targets. Conversions across virtual bases are ill-formed under C++
        `[conv.mem]`; preserve diagnostics for them instead of treating them as
        an implementation feature. The full `test-cxx-member-pointer-data`
        gate passes after fixing aggregate copy assignment from an xvalue: both
        native backends now unwrap the reference's aggregate type and copy from
        the source object's address. The gate covers i686/AMD64 generation,
        seven verified-IR functions on both targets, generated x64 execution,
        GCC C++20, and expected access/ambiguity diagnostics.
    - [x] Check non-public inherited-member pointer formation in friend
          contexts against the declaring access and the C++ protected
          designating-class rule. Cover a base friend naming an inherited
          private member, a derived-class friend naming an inherited protected
          member, and rejection of `&Base::protected_member` from a derived
          member on i686/AMD64; `test-cxx-member-pointer-data` also executes
          both positive cases on the host.
    - [x] Let a directly declared derived member function hide a same-named
          inherited data member during `&Derived::name` lookup; check the
          member-function pointer is invoked (not the hidden base field) on the
          host and compile both target architectures against GCC C++20.
    - [x] Select a directly declared derived data field over an inherited
          same-named field during `&Derived::name`; execute both pointers and
          verify the base and derived subobjects retain distinct values on the
          host after i686/AMD64 generation and GCC C++20 acceptance.
    - [x] Preserve access granted to an ordinary non-template friend free
          function from its in-class declaration through the matching
          out-of-class definition. Verify direct private access, inherited
          protected object/member-pointer access, rejection of invalid
          protected designators, and rejection of a derived friend accessing a
          base-private member on i686/AMD64 plus host execution.
    - [x] Reuse a namespace-scope class identity from its forward declaration
          through the later definition, and keep repeated forward declarations
          (including one after completion) attached to that identity. Verify a
          free function declared as a friend by two classes can access both
          private members from its later definition; GCC accepts, and the RCC
          `test-cxx-member-pointer-data` and full `test-cxx` gates pass.
    - [x] Complete inherited name lookup for hidden/ambiguous paths and the
          remaining inheritance/access combinations. Direct hiding and
          non-field names, inherited field/function ambiguity, repeated
          non-virtual subobjects, `using` disambiguation/re-exposure (including
          transitive `using`), shared virtual bases, and public/protected/private
          inheritance access are covered. Inline inherited lookup is exercised
          in a member body. `make SHELL=cmd.exe
          RCXX_TARGET=build/namespace-rcc++.exe
          LDFLAGS=build/debug-inline-compat.o test-cxx-member-pointer-data`
          passed, including i686/AMD64 generation, verified IR, generated x64
          and GCC C++20 host execution, and expected ambiguity/access errors.
          The temporary linker compatibility object only bridges an unrelated
          in-progress debug-inline API edit in the shared checkout.
    - [x] Complete direct-field lookup from an in-class inline member body in
          non-template classes. Pointer formation is deferred until the class's
          completed layout and lookup set, covering private fields declared
          before and after the body. The focused i686/AMD64 gate, nonzero-offset
          generated x64 host execution, and GCC C++20 host execution pass.
    - [x] Carry inline data-member-pointer designators through class-template
          member cloning and specialization. Resolve the field and its final
          offset against the concrete specialization before semantic analysis;
          substitute the member-pointer owner in cloned `auto` declarations as
          well. `test-cxx-member-pointer-data` covers `int` and `double`
          specializations with distinct offsets and passes i686/AMD64
          generation, generated x64 host execution, and GCC C++20.
    - [x] Parse an in-class-defined friend function template as a namespace
          template and propagate its granting classes to instances. Merge an
          identical unconstrained type-parameter declaration with its later
          namespace definition and with matching friend declarations from a
          second class. Test private writes through both grants, external
          definition lookup, and unauthorized access rejection. The
          i686/AMD64 `test-cxx-friend-function` gate passes, and GCC C++20
          accepts the positive fixture.
    - [x] Diagnose a duplicate definition for a matching in-class friend
          function template when its namespace-scope definition is repeated;
          the diagnostic is checked for i686 and AMD64.
    - [x] Keep an in-class friend function template hidden from ordinary and
          qualified namespace lookup until a matching namespace-scope
          declaration is present. Admit it through bounded ADL only when an
          argument has the granting class, a derived class whose base chain
          includes it, or a class carried by a class-template type argument.
          Verify direct, derived, and template-argument ADL; reject unrelated
          unqualified, qualified, and unrelated-template-argument calls; and
          verify that a later namespace definition restores ordinary lookup
          without granting access to unrelated specializations. Traverse
          nested associated types without an artificial depth cutoff; a
          36-level class-template argument chain is covered. The i686/AMD64
          friend-function gate and GCC C++20 comparison pass.
    - [x] Merge defaults for matching type and bounded integral non-type
          template parameters across friend and namespace-scope redeclarations,
          including `U = T` and `M = N + 2` with renamed parameters. Preserve
          earlier defaults when the friend is later made visible; allow a
          default to be introduced only after an intervening namespace-scope
          declaration without one. Reject defaults on a non-defining friend,
          on the first namespace declaration after a hidden friend, and
          repeated type or integral non-type defaults. The i686/AMD64
          friend-function gate passes with x64 host execution; GCC C++20
          accepts the positive fixture and rejects all four invalid fixtures.
    - [x] Match friend function-template redeclarations with equivalent
          one-type-parameter template-template signatures and merge their
          defaults. Verify an earlier and a later `Box` default, instantiate
          `Box<T>` from the function body, retain the default when only the
          first type argument is explicit, and diagnose a repeated template
          default. The i686/AMD64 friend-function gate passes with x64 host
          execution; GCC C++20 accepts the positive fixture and rejects all
          five invalid fixtures.
    - [x] Match constrained friend-template redeclarations across simple,
          type, nested, and compound requirements in source order. Map renamed
          requires-expression parameters by nested scope and position, including
          a nested requires-expression that refers to an outer local parameter.
          Execute the positive friend call and reject a declaration whose
          requirement order differs on i686/AMD64; the focused friend gate and
          GCC C++20 comparison pass. Verify compound return-type matching with
          `std::same_as<int>` and reject a mismatched `std::same_as<long>` friend
          declaration as a separate ambiguous overload on both targets.
    - [x] Preserve the enclosing template scope after parsing a friend
          function-template declaration. Verify a simple requirement that calls
          an in-class-defined member function across friend/namespace
          redeclarations, run the positive case on i686/AMD64, and reject a
          redeclaration whose call argument expression differs as an ambiguous
          overload on both targets; GCC C++20 agrees.
    - [x] Compare structural identity for requires-expression subscript,
          assignment, comma, unary `noexcept`, `typeid` and string-literal
          simple requirements while mapping renamed local parameters by
          position. A dedicated target is part of `CXX_REGRESSION_TARGETS`; the
          positive friend call executes after i686/AMD64 generation, while a
          changed subscript expression is rejected with one exact ambiguity
          diagnostic and no `.ro` on either target. GCC C++20 agrees.
    - [ ] Complete constraint equivalence for remaining expression forms,
          concept normalization, and the full standard constraint model;
          template-template defaults/signatures
          beyond the one-type-parameter form, non-type defaults outside the
          supported integral constant-expression evaluator, general overload/redeclaration
          matching beyond the tested type/integral-non-type and identical-pack
          forms, and the remaining standard friend cases.
    - [x] Merge matching friend function-template redeclarations whose
          template parameter list contains the same type pack and whose
          function parameter pack shapes match. Accumulate friendship granted
          by two classes, then merge the namespace definition; execute calls
          with multiple pack arguments for both granting classes. The
          i686/AMD64 friend-function gate passes with x64 host execution, and
          GCC C++20 compiles and executes the same fixture.
    - [x] Search the exact associated namespace and its transitive inline
          namespace set for ADL declarations. Normalize inline-namespace
          entities to their innermost enclosing non-inline namespace; do not
          incorrectly search unrelated enclosing non-inline namespaces or
          follow using-directives. Test nested-namespace and both inline-set
          directions, plus an outer-namespace rejection. The i686/AMD64
          friend-function gate and GCC C++20 comparison pass.
    - [x] Keep ordinary in-class non-template friend functions hidden from
          global ordinary and qualified lookup, admitting them only through
          ADL when an argument is the granting class or a derived class.
          Preserve visibility when an ordinary namespace declaration precedes
          the friend declaration.
          The i686/AMD64 friend-function gate verifies accepted owner-class
          calls, unrelated unqualified and qualified rejection, later
          namespace-definition visibility, and GCC C++20 comparison.
    - [x] Implement defined, nonvirtual, non-overloaded member-function
          pointers for unqualified, `const`, `volatile`, and `const volatile`
          methods: preserve the owner and method cv in the type, form its code
          address, and invoke it through `.*` and `->*` with an ABI-level
          implicit object argument. Verify Itanium names against GCC, including
          repeated owner-type substitutions and rejection of dropped cv. The
          focused `test-cxx-member-pointer-functions` test generates i686/AMD64
          code and executes the AMD64 output; the full `test-cxx` suite passes.
    - [x] Extend member-function pointers to target-typed overload resolution,
          inherited lookup/access and owner conversions, ref/noexcept-qualified
          methods, and virtual dispatch. Both native backends and typed SSA use
          the Itanium `<ptr, adj>` representation, including direct and virtual
          method encoding, null-preserving adjustment, ABI arguments/returns,
          receiver adjustment, virtual-base object lookup, and virtual dispatch.
          `test-cxx-member-pointer-functions` covers size, null/equality,
          parameter/return passing, multiple-inheritance owner conversion and
          round-trip equality, ref/noexcept conversions, friend access, private
          and ambiguous lookup, invalid repeated/virtual owner paths, and
          virtual dispatch. i686/AMD64 object generation passes; generated x64
          execution and GCC C++20 name comparison pass. The typed-SSA fixture
          emits 12 functions with zero fallback notices at `-O0` and `-O2` on
          both targets. No placeholder lowering is used.
    - [x] Resolve a unique supported nonvirtual member-function address inside
          an inline member body after the class methods are registered; form
          the same pointer type as an out-of-class `&Class::method` and execute
          it through `.*` on i686/AMD64 generation and x64 host execution;
          compare the fixture with GCC C++20. `test-cxx-member-pointer-functions`
          passes.
    - [x] Resolve a later-declared, in-class-defined static member-function
          address inside an inline member body as an ordinary function pointer,
          then call it without an implicit object argument. The
          `test-cxx-member-pointer-functions` gate passes i686/AMD64 generation,
          generated x64 host execution, and GCC C++20.
    - [x] Resolve a unique inherited nonvirtual, non-overloaded method in
          `&Derived::method` using the registered base method, preserve the
          declaring base as the pointer owner, and apply inherited access
          rules. Verify the Itanium function-signature name against GCC,
          execute the derived-object call on the x64 host, and reject forming
          a pointer through a private base on i686/AMD64.
    - [x] Resolve a target-typed overloaded member-function address by exact
          return/parameter/cv signature and owner match in declarations,
          assignments, and function arguments. Compare the Itanium wrapper
          name with GCC, execute non-const/const and parameter-overload cases
          on x64, and reject missing-target/no-match cases on i686/AMD64.
    - [x] Lower calls through supported nonvirtual member-function pointers
          into typed SSA by converting their pointer-width code-address value
          to the backend's indirect-call pointer type. Test dot/arrow and all
          supported method cv forms on i686/AMD64 at `-O0` and `-O2`; the
          expanded gate below checks the exact function count and zero fallback
          notices on each target.
    - [x] Include overloaded member-function address selection, local
          pointer initialization, typed function-argument and return contexts,
          indirect calls, and null round trips in the verified-SSA regression.
          Require twelve emitted functions and zero fallback notices on
          i686/AMD64 at `-O0` and `-O2`.
  - [x] Preserve member-pointee `const` through same-owner and combined
        derived-owner conversions, reject qualification removal, and require an
        lvalue for built-in scalar assignment through an xvalue-selected member.
        Keep valid class xvalue copy assignment working; a host regression caught
        address assignment in this path, now fixed in both native backends.
        Verify positive and negative cases on i686/AMD64 with
        `test-cxx-member-pointer-data` and compare the positive source against
        GCC C++20.
  - [x] Preserve xvalue category for a non-reference data member selected
        through an xvalue object; sema, `decltype(auto)`, and both i686/AMD64
        codegens agree. Reference data members remain lvalues. Cover reference
        returns and execution in `test-cxx-function-template-references`.
  - [x] Lower reference data-member access through its stored referent address
        and use the referred-to type for reads and scalar writes. A templated
        reference-member constructor/read/write regression passes i686/AMD64
        generation and execution at default optimization and `-O2` in
        `test-cxx-class-template-methods`.
  - [x] Lower templated reference-member initialization and access through
        typed SSA: pass reference constructor arguments as addresses, preserve
        the referent address in the member slot, and dereference it for reads
        and writes. `test-verified-cxx-reference-local` emits 30 functions
        with zero fallback and executes generated `.ro` files on i686/AMD64 at
        `-O0` and `-O2`.
  - [x] Preserve a named class xvalue through explicit `static_cast<T&&>` and
        cv-qualified virtual-base reference binding; apply the vbtable adjustment
        exactly once through local initialization and reference-parameter calls.
        Verify both target codegens and x64 execution, including diamond layout
        and destructor ordering, in `test-cxx-function-template-references`.
  - [x] Preserve the complete derived temporary when an explicit
        `static_cast<Base&&>` binds to a public non-virtual or virtual base;
        apply the base adjustment after selecting the lifetime-extended stack
        slot, and verify destructor order plus virtual-diamond member access
        with i686/AMD64 generation and x64 execution in
        `test-cxx-function-template-references`.
  - [x] Deduce local `auto&&` bindings from both lvalue and xvalue initializers,
        preserve aliasing through reference collapsing, and verify i686/AMD64
        code generation plus x64 execution in `test-cxx-function-template-references`.
  - [x] Lower scalar local reference aliases as pointer-backed locals in typed
        SSA, preserving read/write aliasing for `T&&`; assert zero fallback on
        i686/AMD64 and execute the mutation test on the host in
        `test-verified-backend`.
  - [x] Materialize scalar prvalues bound to local references in stable
        function-frame storage, including lifetime extension for `const T&`;
        verify the value survives a subsequent call on i686/AMD64 codegen and
        x64 execution in `test-cxx-function-template-references`.
  - [x] Extend nontrivial aggregate prvalue lifetime for both `const T&` and
        `T const&` local bindings, preserve the temporary across later calls,
        and run destructors once in reverse declaration order at scope exit;
        verify i686/AMD64 generation and x64 execution in
        `test-cxx-function-template-references`.
  - [x] Preserve a complete derived prvalue when a local reference binds to
        its non-virtual or virtual base; initialize virtual-base tables before
        adjusting the reference, and run derived, direct-base, and virtual-base
        destructors exactly once in reverse lifetime order, including inherited
        implicit cleanup. Verify i686/AMD64 generation and x64 execution in
        `test-cxx-function-template-references`; the complete `test-cxx` gate
        and related virtual-base, array-destructor, member-lifetime, and global-
        constructor gates pass.
  - [x] For non-virtual, `noexcept` destructor trees without class-array or
        custom cleanup subobjects, explicitly invoked user destructor bodies
        destroy members and direct bases in reverse construction order after
        the body. Complete scope-exit destruction runs exactly once. Verify
        i686/AMD64 emission with zero fallback and x64 direct-call/scope-exit
        execution in `test-verified-cxx-destructor` and
        `test-cxx-destructor-body`; the complete `test-verified-backend` gate
        passes.
  - [x] Extend explicit-destructor subobject cleanup to fixed-size class-array
        members, including multidimensional arrays. Lower one reverse-order
        runtime walk over every element in legacy x86/x64 and typed SSA; verify
        i686/AMD64 emission with zero fallback and x64 execution of
        body -> `[1][1]` through `[0][0]` -> base order (`943211`). The legacy
        explicit-call and automatic-scope tests also pass. The complete
        `test-cxx`, `test-verified-backend`, `test-optimize`, and
        `test-debug-info` gates pass.
  - [x] Extend explicit-destructor subobject cleanup through validated scalar
        cleanup-hook wrapper members. The enclosing destructor body runs first,
        then the validated member cleanup runs exactly once; verify automatic
        scope cleanup in the legacy backend and explicit destruction in typed
        SSA, with order `94`, i686/AMD64 emission, and zero fallback in
        `test-cxx-destructor-body` and
        `test-verified-cxx-destructor`. The full `test-cxx` and
        `test-verified-backend` gates pass.
  - [x] Extend explicit-destructor subobject cleanup through complete-object
        virtual bases for validated `noexcept` trees. Save the evaluated
        receiver before the destructor body, then destroy direct bases and
        shared virtual bases exactly once in reverse order. Verify order `9321`
        and receiver mutation safety in legacy x64 execution, i686/AMD64 code
        generation, and typed-SSA zero-fallback emission in
        `test-cxx-destructor-body` and `test-verified-cxx-destructor`.
  - [x] Preserve explicit-destructor subobject cleanup when the explicitly
        invoked root destructor throws but every remaining base/member
        cleanup is `noexcept`. Register callbacks with the runtime's current
        exception frame across the call boundary; preserve the saved receiver
        and run reverse-order cleanup exactly once. Verify catch value `47`,
        receiver mutation, order `9321`, i686/AMD64 emission, and x64 runtime
        in `test-cxx-exception-cleanup`.
  - [x] Lower that throwing-root cleanup in typed SSA by registering the
        `noexcept` base/member callbacks with the dynamic current exception
        frame before the root call, then unregistering before normal reverse-
        order destruction. Verify both runtime symbols are present, with zero
        fallback for i686/AMD64 in
        `test-verified-cxx-explicit-throwing-destructor`.
  - [x] Extend throwing cleanup to subobject destructors that may themselves
        throw. Sema now carries the throwing-destructor allowance through
        nested bases and members; typed SSA registers their callbacks and
        drains them in reverse order. The dedicated
        `test-verified-cxx-explicit-throwing-destructor` covers a potentially
        throwing base and member with zero fallback on i686/AMD64. Runtime
        cleanup now preserves unconsumed records
        during normal scope exit, catches a cleanup exception in the frame being
        left, and terminates if a callback throws while another exception is
        unwinding. `test-cxx-exception-cleanup` verifies partial progress/order
        `921` and catch value `53`, normal-leave catch value `61`, and isolated
        double-throw termination. The production `rin_runtime.c` builds into
        signed runtime RLLs for both architectures in
        `test-rinvalidate-dynamic-tls`; bootstrap source syntax checks pass for
        both target widths. The broader cleanup fixture pins its one unrelated
        `dependent_dmi` fallback explicitly.
  - [x] Resolve data-member access exposed through a virtual base using the
        active subobject's vbtable and member-in-base offset; verify inherited
        access from both arms of a shared virtual diamond during destruction,
        direct and pointer-member access through both arms, and exactly-once
        virtual-base cleanup, on i686/AMD64 codegen and x64 execution in
        `test-cxx-function-template-references`.
  - [x] Represent object destructor cleanup as nested cleanup plans so large
        automatic arrays use reverse-order runtime loops instead of a fixed
        per-element expansion; connect normal scope exits, exception callback
        registration/unregistration, global finalizers, and optimizer analyses.
        Verify with a 4101-element local array plus existing array/member/
        reference lifetime gates on both target codegens and x64 execution.
  - [x] Rebind constructor parameters and `this` through nested scalar member-
        initializer expressions, including member calls. The move-constructor
        regression verifies i686/AMD64 objects and x64 execution in
        `test-cxx-inline-aggregates`.
  - [x] Complete constructor-expression rebinding for every current
        expression-bearing AST form in both native backends. Generic/requires
        expressions, lambda captures, pack-expansion patterns, temporary
        cleanup plans, ownership-move/close metadata, and temporary-result
        aliases are recursively rebound; constructor identifiers match their
        resolved parameter declaration so nested scopes cannot capture them by
        name. Unknown future expression kinds emit a diagnostic instead of
        lowering with stale constructor references. The focused build and
        runtime regression pass in `test-cxx-inline-aggregates`; the complete
        `test-cxx` suite also passes after this follow-up. The i686 and AMD64
        objects are generated, i686 cleanup symbols/sections are inspected,
        and the x64 host executes the observed custom-move regression. The
        aggregate `test-ci` remains incomplete here because its WSL bootstrap
        command is denied by the host (`E_ACCESSDENIED`); do not treat this as
        a complete production-gate result.
  - [x] Verify reverse-order runtime finalization for large defined
        namespace-scope arrays using 4101-element explicit-empty and
        no-initializer arrays; verify reverse element and declaration order on
        both target codegens and the x64 host in `test-global-finalizers`.
        Function-local static destructors and TLS forms requiring unsupported
        generated default-constructor or dynamic-aggregate lowering remain open.
        Supported forms now use per-object guards and first-use cleanup
        registration; exception retry/order and runtime acceptance remain open.
  - [x] Preserve C++ conditional-expression lvalue/xvalue category and exact
        cv-qualified result type when both operands match; lower the selected
        object address on i686/AMD64 and test reference returns, `decltype(auto)`,
        and narrow-character assignment in `test-cxx-function-template-references`.
  - [x] Preserve C++ comma-expression lvalue/xvalue category in reference
        returns while evaluating the left operand; verify aliasing and its side
        effect on i686/AMD64 code generation and x64 execution in
        `test-cxx-function-template-references`.
  - [x] Read bit-field metadata only from member-expression AST nodes in both
        assignment backends; conditional expressions share union storage with
        those fields and must not be misidentified as bit-fields.
- [ ] remaining full Itanium ABI、`type_info` API、complete static/TLS
      destructor semantics
- [ ] static/TLS destructor and exception cleanup interaction. Both native
      backends use guarded first-use initialization for supported
      function-local static and destructible TLS objects, connect guard-abort
      callbacks against the dynamically active exception frame, and register
      cleanup through `__cxa_atexit`/`__cxa_thread_atexit`. Constructor-bearing
      function-local TLS now takes the dynamic initialization path instead of
      being mistaken for zero initialization.
  - [x] Throw from a function-local class-static constructor on its first
        attempt, verify current-frame guard abort and successful retry, then
        verify DSO-matched reverse `__cxa_atexit` destruction and idempotent
        finalization under the i686/AMD64 POSIX host exception harness.
  - [x] Apply the same throw/retry/current-frame cleanup checks to a
        function-local `thread_local` class, verify its constructor runs,
        `__cxa_thread_atexit` receives registrations, and three TLS destructors
        run once in reverse order on the i686/AMD64 POSIX host harness.
  - [x] Apply throw/retry and per-thread destructor registration to a
        namespace-scope `thread_local` class with a dynamic constructor; verify
        its first-use guard aborts on throw, its next access initializes once,
        and its destructor joins reverse-order exactly-once TLS finalization on
        the i686/AMD64 POSIX host harness.
  - [x] Emit local-exec TLS data and relocation records from `-S`, assemble
        both target variants, and verify `R_386_TLS_LE` / `R_X86_64_TPOFF32`
        records with the host object inspector before executing the generated
        retry/finalization cases.
  - [x] Execute RCC-generated thread-local reference cleanup through the
        production `rin_atexit_registry.inc` and `rin_exit_lifecycle.c` in the
        POSIX pthread host gate. Verify the linked `__cxa_thread_atexit` and
        `__rin_cxa_thread_finalize` symbols come from the RinOS registry,
        each worker finalizes its TLS callbacks, and process/fini finalizers
        run once.
  - [x] Correct i686 cdecl argument order for function-local static
        `__cxa_atexit`; verified generated callback/object/DSO values and
        successful destructor execution.
  - [ ] Run the same regression against the shipped RinOS `rincrt` on target
        systems; host harness coverage does not replace hardware/runtime
        acceptance.

## 4. IR / optimization

- [ ] aggregate/vector/exceptionを含む全frontendのtyped SSA lowering
  - [x] Lower C23 variably modified `typeof` expressions, VLA typedef-bound
        capture, cast type-name bounds, and dynamic `sizeof(VLA)` into typed
        SSA. `test-c23-typeof-type-name` requires five verified functions and
        zero fallback on i686/AMD64, then executes both objects; the fixture
        covers single-evaluation and shared typedef bounds.
  - [x] `switch`の`case`ラベルを`while`/`do`/`for`本体内から収集し、通常のswitch
        dispatchとloop backedgeを保ったverified SSA CFGへlowerする。i686/AMD64
        `-O2` emissionとx86_64通常／最適化後実行を回帰検証
  - [x] `switch`内のgoto label配下にある`case`を収集し、前段caseからのgotoと
        switch直dispatchを同じlabel/case CFGへ合流させる。両archの通常/O2で
        fallbackなし、x86_64で両経路を実行検証
  - [x] 偽になる条件式の内側にあるnested `case`へswitch dispatchする経路を、
        AMD64 verified backendの`-O0`/`-O2`でfallbackなし生成し、case/defaultの
        runtime結果を検証
  - [x] `do`/`for`本体の`return`/`break`終端をSSA CFGとして保持し、continue edgeが
        必要とするcondition/increment blockも検証する。switch内caseのreturn/break/
        continueを両arch通常/O2でfallbackなし、x86_64実行で検証
  - [x] i686 cdeclの64-bit整数を、EDX:EAXのverified SSA return-pair、8-byte引数、
        local/global load、narrow cast、加減算のcarry/borrow、bitwise、
        signed/unsigned比較、0..63-bit shift、direct／間接function-pointer call、
        div/modへ接続し、
        実行回帰で検証
  - [x] i686 wide-scalarを検証済みのlow/high i32 SSA pairとして扱い、pair
        invariant、符号／ゼロ拡張、narrow integer／pointer cast、64-bit shift
        count、演算、conditional phi、cdecl引数とEDX:EAX戻り値を一貫して接続。
        scalar i64を32-bit MIRへ漏らす経路は明示的に拒否する
  - [x] Keep aggregate reference casts and reference-returning calls as object
        addresses in SSA; verify a user-defined `T&&` conversion return has no
        fallback on i686/AMD64 and execute the generated x64 `.ro` alias test
        in `test-verified-cxx-reference-return`.
  - [x] Inline a non-virtual direct base constructor in typed SSA when it is
        `noexcept`, has an empty body, and initializes scalar base fields from
        forwarded scalar parameters. Verify the derived conversion-return path
        has zero fallback on i686/AMD64 and execute its x64 `.ro` result check
        in `test-verified-cxx-reference-local`.
  - [x] Lower supported trivial-aggregate conditional prvalues into one
        branch-selected object slot and pass that slot to a reference parameter;
        verify i686 sret and x64 register-return paths emit without fallback,
        then execute the generated x64 `.ro` in
        `test-verified-cxx-conditional-aggregate`.
  - [x] Lower non-throwing class-prvalue comma expressions bound to reference
        parameters through typed SSA, execute fixed-member destructor plans
        after the containing call in reverse construction order, and verify
        nested parent/member cleanup, single and paired temporaries, exactly-once
        cleanup/comma side effects, fallback-free i686/AMD64 objects, and x64
        execution in `test-verified-cxx-temporary-cleanup`. Fixed-size array
        loops in call-temporary cleanup plans are covered separately.
  - [x] Register flat `noexcept` cleanup callbacks for a fully constructed
        class-prvalue reference argument before a potentially throwing call;
        on normal return, unregister before inline cleanup, and on throw let the
        active exception frame run the cleanup before the handler. Verify the
        regular x64 throw/normal paths (results `472`/`22`) and zero typed-SSA
        fallback for i686/AMD64 at `-O0`/`-O2`, including runtime registration
        imports, in `test-verified-cxx-throwing-temporary`.
  - [x] Lower same-type noexcept class-prvalue conditional arguments bound to
        reference parameters. Pass the final lifetime-owner storage directly
        to the selected branch's sret call or capture a one-/two-register
        aggregate return directly into that storage; run the validated
        fixed-member destructor plan once after the outer call. Verify both
        branch choices, cleanup order, fallback-free i686/AMD64 objects, and x64
        execution in `test-verified-cxx-temporary-cleanup`. A non-virtual,
        `noexcept` ordinary member-function call returning the same class is
        also covered as a branch arm. Resolved `noexcept` conversion-function
        calls are covered as conditional leaves in
        `test-verified-cxx-conditional-conversion-cleanup`. Named-receiver
        field getters with representation-safe class copies are also covered;
        temporary receivers, other inline member calls, other conversions,
        potentially throwing expressions, and automatic-object cleanup remain
        outside this conditional-temporary subset.
  - [x] Validate noexcept fixed-member cleanup plans recursively for class
        prvalue reference arguments of a selected conditional branch call;
        emit the inner temporary cleanup immediately after that call and the
        conditional result cleanup after its consumer. Verify both branch
        choices, inner/outer cleanup order, fallback-free i686/AMD64 objects,
        and x64 execution in `test-verified-cxx-temporary-cleanup`.
  - [x] Recursively lower nested same-type class-prvalue conditionals when
        their leaves are supported noexcept calls. Verify both nested branch
        choices, exactly-once destruction of the selected temporary,
        fallback-free i686/AMD64 objects, and x64 execution in
        `test-verified-cxx-temporary-cleanup`.
  - [x] Lower resolved `noexcept` conversion-function calls as leaves of a
        same-type class-prvalue conditional passed to a reference parameter.
        Verify both selected conversions and exactly-once destruction in the
        focused fixture, with zero typed-SSA fallback on i686/AMD64 at `-O0`
        and `-O2`, GCC C++20 runtime, legacy i686 object generation, and legacy
        AMD64 execution in `test-verified-cxx-conditional-conversion-cleanup`.
  - [x] Accept a resolved `noexcept` field getter returning a reference to a
        representation-copyable class member as a conditional lvalue leaf.
        Keep a class-prvalue receiver alive through the conditional's member
        copy and consumer call, then destroy the result temporary before the
        receiver. Verify both arms and cleanup order, zero fallback and object
        execution on i686/AMD64 at `-O0` and `-O2`, and legacy AMD64 execution.
        Also verify cleanup when the consumer throws at `-O0` and `-O2` on both
        targets.
        GCC C++20 and legacy AMD64 exception-unwind execution also pass;
        legacy i686 exception assembly is generated and assembled. The full
        regression is `test-verified-cxx-conditional-field-accessor-cleanup`.
    - [x] Preserve copy-initialization for a same-type class prvalue
          conditional's named lvalue arm and invoke the selected user-defined
          copy constructor directly into the shared result object. Verify both
          operand orders and selected arms, exact copy/destruction counts,
          GCC C++20, verified i686/AMD64 O0/O2 with zero fallback, legacy
          i686 assembly, and legacy AMD64 execution in
          test-verified-cxx-conditional-copy-constructor.
    - [x] Preserve move-initialization for direct rvalue-reference cast,
          noexcept getter, and comma-composed xvalue arms in a same-type
          class-prvalue conditional, invoking the selected user-defined move
          constructor directly into the shared result object. Verify both
          operand orders and selected arms, exact move/copy/destruction counts,
          GCC C++20, verified i686/AMD64 O0/O2 with zero fallback, legacy i686
          assembly, and legacy AMD64 execution in
          test-verified-cxx-conditional-move-constructor.
    - [x] Extend copy-initialization to non-identifier lvalue arms: an
          indirect lvalue, a class member, and a noexcept getter returning
          `const T&`. Verify both operand orders and selected arms with exact
          copy/move/destruction counts, GCC C++20, verified i686/AMD64 O0/O2
          with zero fallback, legacy i686 assembly, and legacy AMD64 execution
          in test-verified-cxx-conditional-move-constructor.
    - [x] Move-initialize from a nested same-type conditional xvalue arm of a
          class-prvalue conditional. Verify both selected xvalue arms and the
          outer prvalue arm with exact move/copy/destruction counts, GCC C++20,
          verified i686/AMD64 O0/O2 with zero fallback, legacy i686 assembly,
          and legacy AMD64 execution in
          test-verified-cxx-conditional-move-constructor.
    - [x] Clean up a nontrivial member already constructed when a conditional
          copy or move constructor throws. Verify exact member/source cleanup
          order and copy/move counts for throwing, successful, and unselected
          arms against GCC C++20, verified i686/AMD64 O0/O2 with zero fallback,
          legacy i686 assembly, and legacy AMD64 execution in
          test-verified-cxx-conditional-throwing-copy-move.
  - [x] Lower fixed-size array-loop cleanup plans recursively for nontrivial
        subobjects of class-prvalue reference temporaries, including nested
        arrays. Emit reverse element destruction and verify the observed order
        in both typed-SSA and regular codegen paths; typed SSA passes `-O0` and
        `-O2` on i686/AMD64 with no fallback in
        `test-verified-cxx-temporary-cleanup`.
  - [x] Lower validated `noexcept` fixed-size array cleanup plans for automatic
        struct/array objects with supported aggregate initialization. Emit
        destruction on lexical-block exit, early return, loop `break` /
        `continue`, and switch `break`, including nested arrays; allocate
        synthetic loop indices before control-flow splits so each cleanup path
        has a dominating slot. Verify reverse destruction on normal/early
        exits, exactly-once loop exits, and both switch cases, with no typed-SSA
        fallback on i686/AMD64 at `-O0` and `-O2` in
        `test-verified-cxx-automatic-array-cleanup`, included by
        `test-verified-backend` and the production CI gate.
  - [x] Register completed reference-bound argument temporaries before
        evaluating a later potentially throwing sibling argument, then verify
        exactly-once cleanup and reverse construction order with one and two
        live temporaries. The `noexcept`-callee regression runs through typed
        SSA with no fallback on i686/AMD64 at `-O0` and `-O2` in
        `test-verified-cxx-throwing-temporary`.
  - [ ] Throwing initializer evaluation before a cleanup owner is fully
        constructed, additional constructor-driven partial construction/unwind
        shapes for automatic reference-bound prvalues,
        potentially throwing cleanup callbacks, VLA forms outside the currently
        verified subset (and VLA interaction with throwing cleanup), and other
        unvalidated automatic cleanup-plan shapes remain outside this subset.
    - [x] Extend partial construction tracking to bounded reference-bound
          struct prvalues with direct class members. Keep the hidden owner
          separate from the reference declaration that stores its cleanup
          plan; register each completed direct member during initialization,
          unregister those actions when the complete object is ready, and let
          the complete plan own normal cleanup. The throwing-member and normal
          destruction-order regression passes with 57 functions and zero
          fallback on i686/AMD64 at `-O0`/`-O2`, plus generated AMD64 and
          legacy-host execution in `test-verified-cxx-throwing-temporary`.
    - [x] Extend bounded reference-bound partial construction to flat,
          non-virtual direct bases with non-throwing aggregate initialization.
          Place two destructor-bearing bases behind a non-empty trivial base
          and verify their nonzero offsets, reverse-order unwind on a later
          throwing member, and handoff to the complete-object cleanup plan on
          success. The
          `test-verified-cxx-throwing-temporary` gate remains at 57 functions
          with zero fallback for i686/AMD64 at `-O0`/`-O2`, and generated
          AMD64 objects plus the legacy host verify failure and normal order.
    - [x] Bind a reference directly to a constructor-created prvalue with
          multiple non-virtual direct bases. A throw from the second base
          destroys the completed first base, a throw from the first destroys
          no incomplete subobject, a constructor-body throw destroys the
          completed member and bases, and success transfers lifetime to the
          reference scope. `test-verified-cxx-throwing-temporary` emits 57
          functions with zero fallback on i686/AMD64 at `-O0`/`-O2`; generated
          AMD64 objects and legacy-host execution verify all four paths.
    - [x] Permit a potentially throwing scalar call while evaluating a later
          base/member constructor argument when its own arguments are
          non-throwing and require no temporary cleanup. If the second-base
          argument throws before that base constructor begins, the first base
          is unwound exactly once (`6701`). The 57-function
          `test-verified-cxx-throwing-temporary` gate passes with zero fallback
          on i686/AMD64 at `-O0`/`-O2`, with verified-object and legacy-host
          execution.
    - [x] Verify a normal scope-exit cleanup whose `noexcept(false)` destructor
          throws into the surrounding handler exactly once. The
          `test-verified-cxx-throwing-temporary` gate emits 57 functions with
          zero fallback on i686/AMD64 at `-O0`/`-O2`; generated AMD64 and
          legacy-host execution both observe result `889` and cleanup order `9`.
- [ ] General loop transformations and cost-aware/interprocedural inlining
  - [x] 同一basic block内の同一direct alloca・同一値型への未観測の上書きstoreを
        除去し、forward済みreadの値を保持する。derived-pointer read/write、
        volatile read、call、型幅違いでは古いstoreを保持し、i686/AMD64のIR
        verifier回帰と`test-optimize`で検証
  - [x] 副作用なし・引数なし・単一整数returnの直接呼出しをO1で限定inline
  - [x] 副作用なし・単一整数returnの純粋整数式を最大8個の引数へ展開し、
        各引数の評価を一回に限定したO1 inlineと両arch実行・call除去回帰
  - [x] 一意なpreheaderを持つ自然ループに対して、純粋typed-SSA命令の
        ループ不変性を支配関係とuse-defで検証してpreheaderへ移動する限定LICMを
        O2/O3へ接続し、移動後のverifierとIR回帰を追加
  - [x] O3の各simplify反復後にLICMを再実行し、trivial header PHIの簡約で
        新たに不変となる式を次の固定点でhoistする。direct IR regressionでO2は
        loop内に保持しO3だけhoistすることを検証し、`test-ir`／`test-optimize`を実行
  - [x] 外部入口が複数ある自然ループで、安全なinvariantと入口を支配するoperandが
        ある場合にLICM preheaderを合成する。header phiの入口値が異なるときは
        preheader phiへ集約し、loop backedgeを保持してCFGを再解析する。phiなし／ありの
        複数入口・branch edge・hoisted value・verifierをdirect IR回帰で検証
  - [x] typed SSAの不変な左シフトは、定数shift幅が結果bit幅未満の場合だけ
        LICMでhoistし、動的または幅外のshift量はloop内に残す回帰を追加
  - [x] 範囲証明のない`fptrunc`／`fptosi`は、overflow・NaN・整数型範囲外の
        入力で無効となる可能性があるため、loopが0回の場合にも実行されるhoistを
        禁止する。direct IR regressionで両変換をloop bodyに保持し、`test-ir`と
        `test-optimize`で検証
  - [x] LICMで、単一のdominantな同型storeにより事前初期化され、loop内storeがなく、
        volatileでなく、address escapeのないdirect alloca scalar loadをpreheaderへ
        hoistする。allocation sizeとload widthも検査し、未初期化・volatile・loop write・
        escaping callは保持するtyped-SSA回帰を追加し、native-Windowsのx86/x64
        `ir_mem2reg_test` variantsで検証
  - [x] 副作用のない単純整数識別子／リテラル引数が関数本体で複数回参照される
        場合も、複雑式のAST共有は行わず安全にO1 inlineし、両archでcall除去と
        実行結果を回帰検証
  - [x] 宣言順に依存しない固定点反復で純粋スカラーinline候補の前方呼出し
        チェーンを解決する。成功したscalar expansionはeligible callを新生せず、
        caller単位の累積予算でcode growthを制限するため、固定8回の上限は不要。
        12段forward-wrapper chainの全call除去と両arch実行を`test-optimize`で検証。
        再帰・aggregate・exception callはこのpassの対象外として保持。
  - [x] 固定点反復を通じたcaller単位の累積展開予算を32 AST nodesに制限し、
        多数の小さなinline callでもcaller全体のcode growthを抑制。48 call-siteの
        fixtureでbudget内外の部分展開と残存callをi686/AMD64 objectで検査し、
        AMD64 SysV host executionおよび`test-optimize`を確認
  - [x] 副作用のない整数引数がinline本体で複数回参照される場合も、対応する
        式木を複製し、引数ごとの展開コストを16ノード以内に制限してO1 inlineへ
        接続。i686/x86_64のcall除去と実行結果を回帰検証
  - [x] 副作用のない整数return式のcast／条件演算子を式木複製の対象へ拡張し、
        型情報を保持したO1 inlineとi686/x86_64のcall除去・実行結果を回帰検証
  - [x] 純粋整数inlineのreturn式全体を64ノード以内に制限し、複数の引数置換で
        上限を迂回しない展開コスト計算と、上限超過時のcall保持を回帰検証
  - [x] 純粋scalar inlineをポインタ戻り値・ポインタ引数・ポインタ加算へ拡張し、
        引数の副作用を複製せず、i686/x86_64のcall除去と実行結果を回帰検証
  - [x] 同じ純粋scalar境界でポインタ間接参照と固定添字アクセスを扱い、
        `*p`／`p[i]`アクセサのcall除去・実行結果を両アーキテクチャで検証
  - [x] C++20のCリンケージ境界から同じ純粋scalarアクセサ群をコンパイルし、
        C++フロントエンド経由のO0/O1・i686/x86_64 call除去と実行結果を回帰検証
  - [x] 純粋scalar inlineで構造体ポインタの`p->field`と`(*p).field`を扱い、
        解決済みフィールド情報を保持したまま両archのcall除去・実行結果を検証
  - [x] ポインタinlineの副作用引数（`((*p += 1), p)`）を拒否してcallを保持し、
        引数の更新が一度だけ実行されることをC/C++・両archで回帰検証
  - [x] 引数付き純粋scalar inlineの形状判定で`sizeof`／`alignof`／`noexcept`を
        受理し、`sizeof *p`ラッパーの両arch call除去と実行結果を回帰検証
  - [x] C++20専用の`noexcept(value)`純粋ラッパーを実オブジェクトで検証し、
        C++ O0/O1のcall保持／除去と非評価結果を両archで回帰検証
  - [x] 不変文字列リテラルを返す純粋scalarラッパーを受理し、データ領域の
        実行検証はこの検査対象外と明記したうえで、両arch/C++のオブジェクト
        call除去を検証
  - [x] 副作用のない組み込みカンマ式を純粋scalar inlineでcloneし、`(value,
        value + 1)`ラッパーのC/C++・両arch call除去と実行結果を回帰検証
  - [x] 純粋scalar inlineのリテラル境界に文字リテラルを追加し、`value + 'A'`の
        C/C++・両arch call除去と実行結果を回帰検証
  - [x] compile-timeに1回だけ実行される副作用なし`for`を、`break`／`continue`／
        `goto`／labelを含まないことを確認してblockへbounded unrollし、両archの
        code-sizeと実行結果を回帰検証
  - [x] 定数初期値・定数境界で必ず0回になる副作用なし`for`を、符号付き／符号なし
        整数の比較規則を保持してinitializerだけのblockへ縮約し、両archの
        code-sizeと実行結果を回帰検証
  - [x] 定数`while (0)`の`do`本体を、loop-transferを含まない場合だけ一回実行の
        bodyへ縮約し、`continue`を含む本体は保持したまま両archの実行を回帰検証
  - [x] 初期値が局所定数として確定するC17 `while (i < literal)`／`<=`／`!=`の
        単位増減bodyを1〜4回へbounded unrollし、body内の宣言・label・loop transfer・
        control escape・induction別変更を除外して両archのcode-size比較と実行を回帰検証
  - [x] 初期値が局所定数として確定するC17 `do-while`の`<`／`>`／`!=`単位増減bodyを
        1〜4回へbounded unrollし、wrap・方向不一致・body内の宣言・label・loop/control
        transfer・induction別変更を除外してi686/AMD64のcode-sizeと実行を回帰検証
  - [x] C17の`while`／`do-while`の定数stride解析を±4から非ゼロの符号付き
        `int64_t`全域へ拡張し、`INT64_MIN`を含むoverflow・方向・`!=`到達性を
        未定義の符号反転なしで証明できる場合だけ1〜8回展開する。`INT64_MAX`を
        超える符号なしstrideは保持する。C17/C++20の大stride・最小負stride・
        未到達`!=`をi686/AMD64 object構造と実行で回帰検証
  - [x] 定数初期値・境界で2〜4回と確定できるC17 `for`を、符号付き／符号なし
        比較とincrement overflow境界を確認した上で、宣言・label・loop-transfer・
        C++ cleanupを含まないbodyだけbounded unrollし、i686/AMD64のcode-sizeと
        実行回帰を追加
  - [x] `i += 1`／`i = i + 1`（`1 + i`を含む）をunit-step inductionとして
        同じzero-trip／2〜4-trip proofへ接続し、volatile induction variableは
        observable accessを壊さないようunroll対象から除外して両arch回帰を追加
  - [x] `--i`／`i -= 1`／`i = i - 1`をdescending unit-step inductionとして
        signed／unsignedのzero-trip／2〜4-trip proofへ接続し、両archの
        code-sizeと実行回帰を追加
  - [x] 定数境界の`i != bound`をunit-step inductionのzero-trip／2〜4-trip
        proofへ接続し、正方向・逆方向の両arch code-size／実行回帰を追加
  - [x] 既存の整数変数を`for (i = literal; ...)`で初期化するC17形式を、
        宣言初期化と同じzero-trip／1-trip／2〜4-trip proofへ接続し、両archの
        code-sizeと実行結果を回帰検証
  - [x] C17 `for`のconstant-stride proofを±4から非ゼロの符号付き`int64_t`全域へ
        拡張し、signed／unsigned inductionのoverflow・方向・`!=`到達性を保持して
        証明済み1〜8-tripだけ展開する。`INT64_MIN`の安全なstep magnitude計算と
        `INT64_MAX`超の符号なしstride／到達不能`!=` loopの保持をC17/C++20
        i686/AMD64 object構造・実行で回帰検証
  - [x] C17 `for`の5-trip／8-tripを展開し、9-tripは8回上限を越えるため
        loop control flowを保持する境界回帰を追加。i686/AMD64のO0/O1 objectで
        local-label数を比較し、生成AMD64 codeを実行。Native Windows runnerも
        `VirtualAlloc`/`VirtualProtect`で実行し、引数付きSysV関数の呼出規約を検証。
        `test-optimize`は既存の`test-ci` production gateに含まれる
  - [x] side-effect-free floating literalからrepresentableなsigned／unsigned
        integerへのcastをO1でtruncation semanticsを保って定数化し、NaN・
        infinity・範囲外の変換はbackendへ残す。i686/AMD64のsize、実行、
        範囲外retention回帰を追加
  - [x] side-effect-free unsigned multiplication by 3／5／6／7を、剰余算術を
        保ったshift/addまたはshift/subへ強度削減し、signed式・副作用式は
        変換対象外のままi686/AMD64の`imul`除去と実行回帰を追加
  - [x] side-effect-free unsigned multiplication by 9〜127をnon-adjacent
        signed-digit shift/add/subへ強度削減し、C/C++ i686/AMD64の代表係数で
        `imul`除去、生成物検査、実行回帰を追加
  - [x] 同じ剰余幅を保つsigned-digit loweringを129〜255へ拡張し、129／255と
        `UINT32_MAX` wraparoundをC/C++ i686/AMD64で実行検証。255のO1 objectが
        明示的binary shift/add参照より短いことも比較し、signed式・副作用式を保持
  - [x] 係数256以上もNAF項数が3以下の場合に限って対象unsigned型の幅まで
        shift/add/subへ変換し、denseな32-bit／64-bit係数は`imul`を維持。
        32-bit境界係数と64-bitの`2^63±1`を含む境界・4,096 deterministic入力を
        AMD64で実行し、i686生成物の命令を検証
  - [x] C17/C++20のside-effect-free signed `/ -2^k`／`% -2^k`を、除算の
        ゼロ方向丸め・剰余符号を保つ算術shift/maskへ削減。i686/AMD64のO0/O1で
        境界値と4,096 deterministic inputsを実行し、side-effect dividendの一回評価と
        optimized `idiv` removalを`test-optimize`で検証。Windows native runnerも
        ABI-aware SysV function pointerでAMD64 C/C++ O1 objectsを実行
  - [ ] 一般のloop transformation、recursive/cost-aware inline、aggregate/exception
        callのinline

## 5. backend

- [ ] DWARF debug/unwind
  - [x] `-g`でrelocatable `.ro`へ関数開始・source file・lineを持つ最小DWARF
        `.debug_line`を出力し、両archのread/link回帰を追加
  - [x] codegenが記録したnested lexical blockの開始offsetを追加の
        `.debug_line` source rowへrelocation付きで出力し、関数入口だけに
        依存しないi686/AMD64 line-table回帰を追加
  - [x] 最小compile unit／subprogram DIE、`.debug_abbrev`／`.debug_str`、
        `low_pc` relocationを追加し、両archのobject/link回帰へ接続
  - [x] `DW_TAG_formal_parameter`／`DW_TAG_variable`へ実在するC/C++ stack
        declarationの名前とEBP/RBP相対`DW_OP_breg` locationを出力し、
        i686/AMD64 object・RLD link回帰で検証
  - [x] VLAのstack slotには動的配列のaddressではなくaddressを保持する
        pointerが格納されるため、VLA localのlocation式だけ`DW_OP_deref`を
        追加し、対象DIEのregister／負offset／opcodeを両archで検証
  - [x] verified IRのsource allocaから宣言を最終x86 frame layoutまで追跡し、
        EBP/RBP基準の実stack offsetをvariable/parameter DIEへ出力。位置を持た
        ない変数へ誤った`Decl.var_offset`を使わないことをi686/AMD64のO0/O2
        object regressionで検証
  - [x] C17/C++20の`-g -O2`でsource declarationに紐づくallocaだけをmem2reg
        から保持し、compiler temporaryのSSA昇格と残りの最適化は継続する。
        parameter/local/nested-local DIEが別々の実frame slotを指すことを
        i686/AMD64で検証
  - [x] stack declarationへ`DW_AT_type`を付与し、基本型・ポインタ型の
        v4 type DIEと、未対応の複合型をscalarと偽らないopaque DIEとして
        i686/AMD64 object回帰で検証
  - [x] stack declarationへ`DW_AT_decl_file`／`DW_AT_decl_line`／
        `DW_AT_decl_column`を追加し、関数・変数ごとのsource file tableを
        line/infoで共有してC/i686・C/x86_64回帰で検証
  - [x] 現行のframe-pointer ABIに合わせてsubprogramへ`DW_AT_frame_base`を
        出力し、i686/AMD64のEBP/RBP base expressionをdebug-info回帰で検証
  - [x] `inline`宣言を実インライン化済みと誤認せず、subprogram DIEへ
        `DW_AT_inline=DW_INL_declared_inlined`を記録し、非inline関数の
        `DW_INL_not_inlined`と両archのdebug-info回帰で検証
  - [x] C/C++のsource-level関数DIEへ関数型のprototype状態から
        `DW_AT_prototyped`を出力し、Cの`f(void)`／旧形式`f()`とC++
        static/non-static member関数の値をi686/AMD64で検証
  - [x] C++非staticメンバー関数の`DW_AT_name`にsource名を出し、mangled
        `DW_AT_linkage_name`を維持しながら、`DW_AT_object_pointer`と
        `DW_AT_containing_type`から人工`this` parameterと所有class DIEを参照し、
        i686/x86_64のobject回帰で両方の参照先を検証
  - [x] static C++メンバー関数でもsource/mangled名を保ち、object pointerを
        捏造せず`DW_AT_containing_type`から所有class DIEを参照する両arch回帰を追加
  - [x] C++ non-static/staticメンバー関数DIEへ`DW_AT_accessibility`を追加し、
      private/protected/publicをi686/x86_64の`.ro`回帰で検証
  - [x] C++ classの通常／bit-field member DIEへ`DW_AT_accessibility`を出し、
        private/protected/publicの3値をi686/x86_64双方のdebug-info回帰で検証
  - [x] subprogram DIEへ実在する関数戻り型の`DW_AT_type`参照を追加し、
        AST型を持たない生成関数には型を捏造せず型無しabbrevを選択する
        両archのdebug-info回帰を追加
  - [x] 現行のframe-pointer prologue／epilogueに対応するDWARF32
        `.debug_frame`のCIE/FDEをrelocation付きで出力し、CFA・saved FP・
        return address規則とloadable imageからの除外を両archで検証。非標準
        prologueの完全なCFIは引き続き未実装
  - [x] CIE/FDEのPC進行を実際の`push fp; mov fp,sp`完了位置へ合わせ、
        epilogueのCFA復帰とsaved FP復元を両archのdebug-info回帰で検証
  - [x] i686/AMD64 over-aligned frameの`mov sp,[fp+spill]; pop fp; ret`
        epilogueも各`ret` PCとして記録し、3つの明示returnと到達不能な
        fallthrough epilogueのCFA復帰を両archの`test-debug-info`で検証
  - [x] verified backendのover-aligned localと複数returnを持つ関数でも、
        i686/AMD64の`-O0`/`-O2` FDEに各returnのCFA復帰が3つ記録されることを
        `test-debug-info`で検証
  - [x] 静的参照一時オブジェクトのvtable設定中にEBP/RBPを一時scratchへ
        流用せず、保存したcaller-saved registerをbaseに使うようcodegenを変更。
        実行時virtual dispatchをi686/AMD64で検証し、frame pointerを維持する。
  - [x] 仮想基底を持つ多相temporaryへの静的参照も追加し、base subobject
        のvtable dispatchまで実行検証。i686/AMD64 codegenとAMD64 host実行に加え、
        GCC C++20 host fixtureもfocused targetから実行する。
  - [x] 非再帰のstruct／union／固定長array／vector型について、実フィールド・
        要素型・byte size・member locationを持つDWARF type DIEを出力し、
        i686/AMD64のobject・link回帰で検証。bit-fieldにはbit size／offsetも
        出力し、aggregate先頭からのdata bit offsetを記録する。
  - [x] 再帰struct／unionのmember type参照をDIE生成後のforward-reference
        patchで解決し、自己参照pointerが実aggregate DIEを指すことを
        i686/AMD64のobject debug-info回帰で検証
  - [x] 完全layout済みC++ classの直接基底を`DW_TAG_inheritance`で表し、
        non-virtual baseは固定subobject offset、virtual baseはRinOSの各subobject
        vbase pointer／relative-offset tableをたどる`DW_AT_data_member_location`
        expressionと`DW_AT_virtuality`で出力。派生型のflatten済み`TypeField`から
        継承メンバーを除外し、public/private複数継承、複数virtual-base table
        index、virtual baseを持つ型をnon-virtual intermediate経由で継承する経路を
        i686/AMD64で検証。未解決／不完全base layoutは引き続き未完
  - [x] source locationを持つtranslation-unit scopeのC/C++ `typedef`
        declarationへ`DW_TAG_typedef`、実基底型参照、file/line/columnを出力し、
        C/C++双方のi686/AMD64 debug-info回帰で検証。C++ namespace scopeの
        `using Alias = Type`とclass内の具体型aliasも`DW_TAG_typedef`として出力し、
        class内aliasのsource location／public・protected・private accessibilityを
        同じ両arch回帰で検証。関数scopeとnested lexical block内の具体型
        `using` aliasも、宣言したscope直下の`DW_TAG_typedef`として出力し、
        関数template instance内ではalias underlying typeもtemplate substitutionし、
        concrete aliasの実型・byte size・source location・scopeをi686/AMD64で
        検証。未instantiateのdependent aliasとunsupported template-definition
        parameter DIEは未完
  - [x] Concrete C++ class-template specializationsへ、実引数型を参照する
        `DW_TAG_template_type_parameter`と、signed/unsigned LEB値を保持する
        `DW_TAG_template_value_parameter`を出力。nested class type、正負のsigned
        値、unsigned 32-bit値をi686/AMD64の`test-debug-info`で検証。
        trailing class-template type packsと、non-dependent integral型を持つ
        signed/unsigned non-type packsはGCC互換DWARF v4
        `DW_TAG_GNU_template_parameter_pack`配下へ実引数ごとのtype/value DIEを
        出力し、empty／複数要素とsigned／unsigned値を同じ両arch gateで検証。
  - [x] Concrete class-template instantiationsのtemplate-template argumentを
        `DW_TAG_GNU_template_template_param`／`DW_AT_GNU_template_name`で出力し、
        globalおよびnamespace-qualified actual template名をGCC DWARF oracleと
        i686/AMD64の`test-debug-info`で検証
  - [x] Concrete class-template template-template parameter packsをparse・保持し、
        `sizeof...(Template)`の0/1/2要素、重複specializationのcache、namespaceを含む
        Itanium manglingをGCCと比較。DWARF v4のGNU parameter-pack DIEと各実template名
        をi686/AMD64 `test-debug-info`で検証
  - [x] dependent class template-template parameter packsを基底指定
        `Bases<int>...`と別class template-idへの`Templates...` forwardingの両方で実体化し、
        空／1／2要素のbase countとobject layoutをGCCと比較、i686/AMD64生成とAMD64実行で検証。
        sourceがpackでないexpansionとellipsis欠落もi686/AMD64でdiagnosticを検証
  - [x] 先行type parameterを宣言型とするconcrete signed／unsigned integral
        non-type packs（`template<class T, T... Values>`）をclass／function
        templateのDWARF parameter-pack DIEへ出力。empty／複数要素、`short`の
        負値、`unsigned short`の高bit値、およびsigned enum型値をi686/AMD64で
        検証。scalar enum NTTPもclass/function templateのDWARFとItanium
        manglingをGCCと比較。同じ値を異なるdependent型でspecializeした場合の
        class-instance cache分離も回帰化
  - [x] Named enum NTTPをconcrete class/function template scalar valueとして
        instantiateし、enum underlying type参照とsigned enumeratorをDWARFへ出力。
        enum型をunregistered conceptと誤認しないlookaheadを追加し、scalar／pack
        manglingのGCC一致、i686/AMD64 `test-debug-info`、named-concept回帰で検証
  - [x] `typename Owner::value_type... Values`と、二段の
        `typename Owner::value_type::nested_type... Values`をintegral non-type
        packの宣言型としてparseし、concrete alias chainの最終型をfunction-template
        manglingとclass／function DWARFへ反映。class consumerとfunction specialization
        のItanium symbolをGCCとbyte-for-byte比較し、Owner型、`short`型参照、-4/19の
        pack値をi686/AMD64 `test-debug-info`で検証。class/function dependent nested
        type、named-concept、template-template、non-type pack expressionの回帰も通過
  - [x] `typename Owner::value_type Value`をdependent scalar non-type parameterの
        宣言型としてfunction template instantiate時にも解決。class／function双方の
        specializationで`short`型と-6のDWARF値をi686/AMD64で検証し、GCCとItanium
        manglingを照合
  - [x] Function-template return/parameterにおけるdependent nested aliasのpointer／
        reference／member-pointer型を両architectureで解決し、owner名をASTへ安定保持。
        2段のdependent alias pathとmember-pointer引数も含め、GCC C++20とItanium
        symbolを照合し、i686/AMD64生成とgenerated x64実行を検証
  - [x] Function-template return／parameterのpointer／reference／member-pointer
        compound dependent declared typeをi686/AMD64のDWARF DIEで検証。
        `test-debug-info`全体が成功
  - [x] Function-template parameter packのdependent nested aliasをpointer／
        reference／member-pointerへ展開し、各要素の実型とmember-pointer ownerを
        i686/AMD64のDWARF parameter DIEで検証。GCC C++20とのItanium symbol一致も
        確認し、`test-debug-info`全体が成功
  - [x] Function parameter packのdependent nested alias expansionについて、
        by-value引数とfixed-bound array lvalue-reference引数を追加検証。
        `short`／`long`の異なるalias型を持つ2 ownerでi686/AMD64のparameter
        DWARF DIEとarray boundを検証し、GCC C++20とのItanium symbol一致および
        `test-debug-info`全体の成功を確認
  - [x] const lvalue-referenceを含むheterogeneous nested-alias function
        parameter pack expansionを追加し、i686/AMD64 formal-parameter DIEの
        reference -> const-qualified type -> alias base typeを検証
  - [ ] その他のdependent function parameter pack expansion、non-integral
        structural non-type packs、および未instantiateのdependent
        alias/template-definition DIEは引き続き未完
  - [x] Concrete C++ function-template instancesにtemplate ownerと実体化済みの
        type/value argumentsを保持し、subprogram DIE配下へtemplate type／
        integral value parameter DIEを出力。i686/AMD64の`test-debug-info`で
        `Value = unsigned short`と`Bias = -7`を検証。trailing type packおよび
        non-dependent integral型のsigned/unsigned non-type packもpack DIEと
        実引数ごとのchild DIEへ出力し、empty／複数要素、負値、高bit unsigned値を
        i686/AMD64で検証。directおよびmulti-hop qualified nested aliasを宣言型とする
        integral packもfunction DIEに実型・値を出力しGCCとmangling照合済み。
        pointer／reference等のcompound／non-integral dependent value packと、
        未instantiateのdependent function-template definition DIEは未完
  - [x] Function-template scalar non-type parameterを値expressionへ置換する際、
        dependent nested-aliasで宣言された実型も具体化してからexpressionへ設定。
        `static_cast<int>(Value)`を含むfunction specializationのi686/AMD64生成と
        GCC一致、全`test-debug-info`回帰で検証
  - [x] Concrete function-template template-template argumentを明示指定および
        deductionで解決し、type parameter／integral non-type parameter signaturesの
        compatible actual template名を保持。Itanium manglingとGNU DWARF v4
        `DW_TAG_GNU_template_template_param`をglobal／namespace-qualified名でGCCと比較し、
        `test-debug-info`のi686/AMD64回帰およびfunction-template overload orderingで検証
  - [x] enum型と列挙子へ`DW_TAG_enumeration_type`／`DW_TAG_enumerator`と
        signed／unsigned constant valueを出力し、unsigned full-width値を含む
        i686/AMD64のobject・link回帰で検証
  - [x] 非再帰function typeへ`DW_TAG_subroutine_type`と戻り型・parameter
        type DIEを出力し、再帰function typeのforward referenceもpatchで
        解決してi686/AMD64のdebug-info回帰で検証
  - [x] const／volatile／restrict／atomic修飾型を対応するDWARF qualifier
        DIEと実在する基底型参照へlowerし、i686/AMD64のglobal variableと
        linked-image debug-info回帰で検証
  - [x] C++ reference declaratorsを保持し、`DW_TAG_reference_type`／
        `DW_TAG_rvalue_reference_type` DIEから参照先型への`DW_AT_type`を
        出力。lvalue/rvalue reference parameterのDIEと参照先base typeを
        i686/AMD64の`test-debug-info`で検証
  - [x] C++ data/function member-pointer型を`DW_TAG_ptr_to_member_type`と
        実メンバー型・containing class型参照で出力し、member-functionの
        cv-qualified type DIEも含めてbyte sizeと参照先をi686/AMD64で検証
  - [x] nested compound statementへ`DW_TAG_lexical_block`を出力し、実際の
        `DW_AT_decl_file`／`DW_AT_decl_line`／`DW_AT_decl_column`とblock内
        local DIEの親子関係をi686/AMD64のdebug-info回帰で検証。block-to-PC
        rangeをcodegenのhalf-open code offsetから`DW_AT_low_pc`／
        `DW_AT_high_pc`へrelocation付きで出力し、両arch object回帰で検証。
        完全なinline attribution/CFIは引き続き未実装
  - [x] nested lexical block内のframe-backed localへDWARF v4 `.debug_loc`
        location listを出力し、blockのdiscontiguous PC ranges、各rangeの
        function-symbol relocation、frame-relative expression、VLA address
        dereferenceを検証。宣言statementのcode rangeが得られる場合はlocation
        list開始を初期化完了PCまでclipし、C legacyでscope開始PCより後になることを
        i686/AMD64のrelocation addend比較で検証。C legacy、C verified O0/O2、
        C++ verified O2の`.ro`回帰と、RLDがdebug-only sectionをloadable image
        から除外する回帰を`test-debug-info`へ接続。全制御フローでの正確な
        lifetime、register/piece locationsは未完
  - [x] verified backendで命令rangeのないframe-backed localのlocation listを
        同一lexical scope内の次の実PCから開始し、scope entryより後になることを
        i686/AMD64のC verified O0/O2で検証。scope末尾に後続PCがないlocalは
        empty `.debug_loc`や偽のframe locationを出さないことも同じ回帰で確認
  - [x] verified statement PC rangeを挿入時に昇順・disjoint unionへ正規化し、
        overlapと隣接rangeを統合。branch scope localのlocation listを
        i686/AMD64のO0/O2で検証し、`branch_value`の開始・終了PCが
        同一関数の外側local `result` のlocation lifetime内に厳密に収まることも確認
  - [x] `for`文を独立したDWARF lexical blockとして出力し、for-init localの
        `.debug_loc`をループ終了PCで閉じる。C legacy、C verified O0/O2、
        C++ legacy/verified O2のi686/AMD64 object回帰で、外側localより短い
        location lifetimeを検証
  - [x] legacy i686/AMD64 codegenで命令を出したstatementの開始offsetを
        source line rowへ対応付け、代入・分岐・returnの`.debug_line`行を
        objectからデコードして両archで検証
  - [x] verified encoderからcallee-saved GPR・実FP相対保存slot・保存完了PCを
        `.debug_frame`まで伝搬し、保存命令完了後だけ`DW_CFA_offset`を有効化。
        CIEにABI-preserved GPRの`DW_CFA_same_value`を定義し、`leave`後は
        CIE ruleへ戻す。non-terminal return後はstack-slot ruleを再適用。
        live-across-call回帰でi686/AMD64のO0/O2 CIE/FDEをdecodeして検証
  - [x] legacy i686/AMD64 codegenで実際に展開したbounded pure-scalar inline
        callへcalleeのabstract-origin DIEとcall-site PC range、宣言元・呼出元
        file/line/columnを出力。header定義を別sourceから呼ぶ`-g -O1`回帰で
        origin参照・PC relocation・DWARF file indexを両archで検証
  - [x] nested bounded inline expansionを親子の`DW_TAG_inlined_subroutine`
        DIEとして出力し、abstract-originにformal parameter DIEを含める。
        `test-debug-info`で両archのnested parent/child、PC range包含、宣言元
        parameterのname/type/locationを検証
  - [x] legacy i686/AMD64のinlined-subroutine DIEに、callee本体直下とnested lexical
        block内のautomatic const scalar localをabstract declarationとconcrete instanceに
        分けて出力。signed/unsigned integer・enum・float/doubleの保存済み定数値を記録し、
        initializerが最適化で消えた場合も再構成する。
        `test-debug-info-inline-expression`でC++20 legacy/verified両backend、i686/AMD64の
        nested block local origin/valueを検証。concrete lexical-block DIE/rangeとmutable localの
        location listは未対応
  - [x] safe scalar inlinerがcleanup・lifetime-sensitive objectのないnested lexical blockを
        arithmetic scalarに限定してsource順に展開し、address-taking／nested control flowを
        拒否してlocal bindingの同一性をDecl単位で保持。`test-optimize`でC17 i686/AMD64の
        O0呼出し保持、O1 call除去、および実行値を検証
  - [x] direct inline callの引数式をIR/codegenのdebug metadataまで保持し、
        signed/unsigned integral parameterに整数定数を渡す場合は、
        concrete `DW_TAG_formal_parameter`へabstract-origin参照とcall固有の
        `DW_AT_const_value`をsigned `sdata`／unsigned `udata`で出力。
        inline展開で整数型parameterへargument castを保持し、表現可能な
        signed変換とC規定のunsigned modulo変換にも対応。legacy/verifiedの
        i686/AMD64すべてで`test-debug-info`を実行し、signed値23、unsigned値
        `UINT64_MAX`、`short`→`int`、`-1`→`unsigned int`を検証。
        `test-optimize`ではruntime引数の変換結果も確認。非定数parameterと
        register/location listは未対応
  - [x] verified backendで最適化inlineのorigin／呼出し位置をIRからMIR・x86
        legalization・encoded PC rangeまで伝播し、relocation付きDWARF inline DIEを
        出力。C++ inline host/leafのabstract origin、call-site file/line/column、
        function内PC rangeをi686/AMD64 `-g -O2 -fverified-backend`で検証。nested
        `host -> middle -> leaf` call-siteのline/columnもfixture上の正確な位置と照合
  - [x] verified C++ inlineを`host -> middle -> leaf`の2段へ拡張し、host内の
        `DW_TAG_inlined_subroutine`親子構造、両call-siteのsource line/column、
        relocation先、child PC rangeのparent containmentをi686/AMD64
        `test-debug-info`で検証
  - [x] verified backendでqualified static member callのinline callee source
        columnを呼び出し式先頭と照合し、DWARF call-siteのline/columnをi686/AMD64
        `test-debug-info`で検証
  - [x] namespace-scope `constexpr` function-pointer変数が互換な関数を直接指す
        場合に限りcalleeを解決し、既存のpure-scalar・副作用・予算条件を通るcallを
        inline化。i686/AMD64 DWARFのcall-site line/columnとhost relocationを検証
  - [x] C/C++の`(*callbacks[N])(Args...)`配列declaratorを解析し、C17 callable
        arrayをi686/AMD64で実行検証。C++20ではnamespace-scope constexpr
        function-pointer arrayの定数添字を安全に解決し、既存のpure-scalar・副作用・
        予算条件を通るcallだけinline化。verified DWARF call-site (`89:12`) とhost
        relocationをi686/AMD64、結果実行をAMD64で検証
  - [x] 関数本体内で初期化された `constexpr` / `const` function pointerと、const要素を
        持つlocal function-pointer arrayについて、直接の関数初期化子と互換型を確認
        できるscalar callをinline化。i686/AMD64の最適化objectを生成し、AMD64でlocal
        function relocationを適用してpointerと定数添字配列の結果を検証
  - [x] namespace-scopeの非constexpr `const` function pointerとconst要素配列も、
        非dynamic initializer・直接の関数target・互換型・定数添字を確認して対象化。
        i686/AMD64 -O0/-O1 objectを生成し、AMD64では間接call比較と実行で検証。
        `test-optimize`は成功。compiler sourceは`8582d8c`から未変更で、同commitの後に
        `test-debug-info`と完全な`test-cxx`も成功済み
  - [x] automatic localのmutable function-pointer scalarと固定長arrayは、関数全体を
        調べて再代入・要素書込み・escapeがないこと、非volatile、直接の互換function
        initializerとscalar callee型の一致を確認できる場合にinline化。arrayは範囲内の
        整数定数添字、または全要素が同じ直接targetを持つside-effect-free可変添字に限定。
        i686/AMD64の-O1 indirect-call形状とAMD64実行を検証
  - [x] scalar local function pointerについて、初期化後のすべての直接代入が同一の
        関数targetで、address/reference escapeやgoto/switchによる初期化迂回がない
        場合も-O1 inline化。条件分岐内の同一target再代入を含め、i686/AMD64の
        indirect-call形状とAMD64実行を`test-optimize`で検証
  - [ ] mutable localの再代入・要素書込み、pointer/reference aliasによるescape、異なる
        targetへの再代入、targetを選びうる可変添字、より一般のaliased/indirect callの
        解析・最適化は未実装。
        calleeを静的に安全確定できない呼び出しは引き続き間接callとして保持
  - [x] 最適化でstorageが除去されたimmutable unsigned scalar localの値を
        `DW_AT_const_value`の`DW_FORM_udata`で保持し、符号付き負値からunsigned型への
        modulo変換と`UINT64_MAX`をi686/AMD64で検証。signed localには`sdata`を使い、
        unsigned値をsigned 64-bitへ切り詰めない。
  - [x] 最適化でstorageが除去されたimmutable `float`／`double` literal localの
        IEEE-754値を`DW_AT_const_value`の`DW_FORM_block1`で保持し、4/8-byteの
        exact bit patternと偽のframe locationがないことをi686/AMD64で検証。
        `test-debug-info`、`test-optimize`、`test-verified-backend`が成功。
  - [x] 最適化でstorageが除去されたimmutable C enum localのsigned値を
        `DW_AT_const_value`で保持し、暗黙の`int`互換underlying representationを
        確認したうえで、DWARF constant値とframe locationなしをi686/AMD64で検証。
        `test-debug-info`、`test-optimize`、`test-verified-backend`が成功。
  - [x] `test-debug-info`でlinked RINのABI v4、単一UNWIND section、
        `READ | UNWIND_DWARF_DEBUG_FRAME` flagsを両architectureで確認し、
        `test-format-validation`から同じdebug-frame形式のRINをrinvalidateへ
        渡して受理を検証。
  - [x] `-g`の有無でruntime `.unwind` FDE coverageを変えず、source locationを
        持たないsynthetic `__rcc_global_init`も含める。i686/AMD64のdebug／
        non-debug object relocation回帰とlinked debug RINのrinvalidate検証を
        `test-debug-info`／`test-format-validation`で確認。
  - [x] Static address constantを直接のglobal/static object identifierから
        nested non-bitfield memberとliteral array indexへ拡張し、元symbolと累積byte
        addendを維持する。`&object.values[1]`をaddend 8としてlegacy／verified
        optimized DWARFのi686/AMD64で検証し、native Windows `test-debug-info`が成功。
  - [x] 関数／lexical-block DIEの`DW_AT_decl_file`を32-bitで出力し、256件を
        超えるsource file tableでもindexを切り詰めない。260個の`#line` fileを
        生成する回帰でfunction DIEとnested lexical-block DIE双方のindex／
        line-table entry対応をi686/AMD64で検証し、native Windows
        `test-debug-info`全体が成功。
- [ ] Extend the existing bounded inline DIE and frame-relative location-list
        coverage beyond the implemented direct-body const scalar values,
        foldable signed/unsigned inline-parameter constants and supported
        integer conversions, and same-typed identifier arguments whose source
        storage is a defined static object or an addressable frame slot and
        whose callee body is a bounded side-effect-free return/if-else tree.
  - [x] Preserve runtime signed/unsigned integer arguments formed by bounded
        unary `-`/`~` and binary `+`, `-`, `*`, signed `/` and `%`, `&`, `|`,
        `^`, `<<`, and `>>` expression trees over same-typed constants and
        addressable frame locals.
        Emit a target-width-correct DWARF expression that loads and normalizes
        signed or unsigned locals, selects arithmetic/logical right shift by the
        result type, width-normalizes each operation, synthesizes signed
        remainder as `a - (a / b) * b` without relying on ambiguous `DW_OP_mod`
        semantics, and leaves the value on the DWARF stack. Decode each
        parameter location and cross-check its source frame slot and exact
        `DW_OP_div`/`DW_OP_neg`/`DW_OP_not` opcodes plus the full remainder
        expression for legacy and verified i686/AMD64 `-g -O1` objects in
        `test-debug-info`.
  - [x] Preserve unsigned `/` and `%` expressions when the operand width is
        narrower than the target address width, so zero-extension keeps each
        value within the signed range understood by generic DWARF stack
        operations. Verify `unsigned int` `/ 3u` and `% 5u` on AMD64 in legacy
        and verified `-g -O1` objects, including the 32-bit normalization,
        exact `DW_OP_div`/synthesized remainder operations, and source frame
        slot. Keep full-width unsigned operands out of signed `DW_OP_div`.
  - [x] Lower full-width unsigned `/` and `%` when the operand width equals
        the target address width (i686 `unsigned int`, AMD64
        `unsigned long long`) without passing full-range values to signed
        `DW_OP_div`. For low divisors, halve the dividend before signed
        division and reconstruct quotient/remainder; for high divisors,
        compare unsigned values by flipping the sign bit and use the resulting
        zero-or-one quotient. Evaluate the emitted DWARF expressions at
        32/64-bit boundaries with low and runtime high divisors in legacy and
        verified `-g -O1` objects through `test-debug-info-inline-expression`.
  - [x] Record i686 inline-call ranges for 64-bit expressions lowered through
        the EDX:EAX pair path. Preserve an unchanged `unsigned long long`
        inline parameter passed from an addressable caller frame slot as a
        frame-relative memory location instead of truncating it to a generic
        32-bit DWARF stack value. Verify the exact location and matching source
        frame slot in legacy and verified `-g -O1` objects.
  - [x] Preserve computed signed and unsigned i686 `unsigned long long`
        inline-parameter values for `&`, `|`, and `^` over two addressable
        frame identifiers. Emit the low/high 32-bit results as separate
        `DW_OP_piece` values and verify the exact source frame slots, operation,
        and evaluated result for legacy/verified i686/AMD64 `-g -O1` objects.
        The focused `test-debug-info-inline-expression` gate passes on POSIX
        and native Windows.
  - [x] Preserve signed and unsigned i686 64-bit inline-parameter results for
        `+`, `-`, and `*` over two addressable frame identifiers. Verify the
        source frame slots, low/high `DW_OP_piece` values, and boundary-value
        evaluation in legacy/verified C and C++20 `-g -O1` objects for both
        architectures with `test-debug-info-inline-expression`; the native
        Windows gate passes.
  - [x] Preserve the inline wide-multiply source locals' location lists and
      exact frame slots when they are declared two lexical blocks below the
      entry function. Verify the evaluated expression in legacy and verified
      i686/AMD64 `-g -O1` objects through `test-debug-info-inline-expression`.
  - [x] Compose runtime i686 64-bit left and logical-right shifts inside
      bounded two-operand inline-parameter addition trees. Split each result
      word across 0, 1, 31, 32, 33, and 63-bit counts, preserve the frame slots
      for the wide source, count, and addend, and evaluate boundary values in
      i686 legacy and verified `-g -O1` objects with
      `test-debug-info-inline-expression`.
  - [x] Recursively compose those runtime shifts through bounded i686 64-bit
      bitwise AND/OR/XOR inline-parameter trees. Preserve the wide source,
      count, and right-hand frame slots and evaluate each word for the same
      shift-count boundaries in legacy and verified `-g -O1` objects through
      `test-debug-info-inline-expression`.
  - [x] Preserve a mutable inline-local location when a compound update reads
        a second runtime value from a distinct caller frame slot. Evaluate
        `initial + delta * 3` across both source locations in verified i686 and
        AMD64 C++20 `-g -O1` objects; the focused
        `test-debug-info-inline-expression` gate passes with zero fallback.
  - [ ] Other unsigned operands wider than the target address width (notably
        i686 `unsigned long long`) in computed expressions beyond the bounded
        pairwise add/subtract/multiply/bitwise operations above, arbitrary
        nonconstant argument expressions, mutable parameters,
        optimized-away/register-only sources, nested lexical-block DIEs/ranges
        and mutable inline locals, tracking
        optimized variables across register and piece locations, declaration
        lifetimes across every optimized CFG edge, and CFI/unwind coverage for
        prologues and epilogues beyond current fixed-frame rules. General
        variable-location implementation remains incomplete.
  - [x] i686 unsigned 64-bit mutable inline parameters accept addressable frame
        inputs and pure constant add/subtract chains. Emit two 4-byte DWARF
        pieces for the initial value and each mutation interval; lower wide
        expressions with their inline call and statement provenance intact.
        Evaluate all three ranges for eight carry/wrap boundary inputs in the
        verified backend through `test-debug-info-inline-expression` (8
        functions emitted, zero fallback).
  - [x] Extend the same i686 location tracking to signed 64-bit inline
        parameters. Evaluate all three intervals at eight positive, negative,
        and 32-bit carry-boundary inputs that stay within signed range;
        verified i686 and x64 builds emit eight functions with zero fallback.
        `test-debug-info-inline-expression` passes.
  - [x] Extend mutable inline-parameter initial and update expressions to a
      scalar sourced through a one-hop local lvalue-reference alias. Read the
      alias slot with `DW_OP_deref`, then load the referred scalar with
      `DW_OP_deref_size`; verify the initial and post-update location-list
      expressions and contiguous PC ranges in i686/x64 verified C++20 objects.
      Both targets emit ten functions with zero fallback, and focused
      `test-debug-info-inline-expression` plus full `test-debug-info` pass.
  - [x] Extend the same mutable inline-parameter locations to `*local_pointer`
      when the pointer and referred scalar are addressable automatic locals.
      Verify pointer-width and scalar-width `DW_OP_deref_size` operations,
      x64 signed 32-bit normalization, and initial/update PC ranges in i686/x64
      verified C++20 objects. Both targets emit twelve functions with zero
      fallback; focused `test-debug-info-inline-expression` and full
      `test-debug-info` pass.
  - [x] Extend the same locations through two- and three-level local pointer
      chains. Verify each pointer-width dereference followed by the scalar-width
      load, x64 signed 32-bit normalization, and contiguous initial/update PC
      ranges in i686/x64 verified C++20 objects. Both targets emit sixteen
      functions with zero fallback; focused `test-debug-info-inline-expression`
      and full `test-debug-info` pass.
  - [x] Preserve mutable inline-local locations across simple reassignment
      (`local = local - constant`) as well as compound assignment and increment.
      Verify the initial value and all four post-statement intervals are
      contiguous and evaluate correctly in i686/AMD64 verified C++20
      `-g -O1` objects; `test-debug-info-inline-expression` passes with zero
      fallback on both targets.
  - [x] Preserve a mutable inline-local location across
      `local = delta ? local + 5 : initial - 2` and a following compound update.
      Evaluate the initial value, both conditional arms, and the later update
      for sixteen input pairs; verify three contiguous PC ranges and zero
      verified-backend fallback on i686 and AMD64 through
      `test-debug-info-inline-expression`.
  - [x] Preserve the conditional initializer's location when a conditional
      reassignment and following compound update produce PC ranges out of
      source-statement order. Insert the initial-value expression at its sorted
      PC boundary; verify the initial and final values across sixteen input
      pairs on i686/AMD64. The optimized conditional assignment has no separate
      value interval, while the adjacent three-interval fixture checks both
      arms. `test-debug-info-inline-expression` and full `test-debug-info`
      pass with zero verified-backend fallback.
- [ ] inline asm constraintの完全検証
  - [x] bounded i686/AMD64固定レジスタ制約、出力lvalue・scalar型、clobber、
        numeric `%N` placeholderの固定レジスタ展開、`%%` escape、および
        `mov source,destination`の実バイト生成を実装。名前付き／modifier／
        unsupported operandは明示診断し、未知制約の黙殺を禁止
  - [x] 固定レジスタoperand同士、operandとclobber、重複clobberの衝突を
        backendへ渡す前に診断し、既存の`=a`出力と`a`入力のtie相当だけを
        維持する両arch回帰を追加
  - [x] 汎用`=r`／`+r` output constraintをi686のECXとAMD64のR10へ
        決定的に割り当て、入力評価・asm本体・lvalueへの結果保存まで実命令で
        lowerする。C/C++両frontend、両archのencoding・execution回帰と、
        `r10` clobberを含む衝突診断を追加
  - [x] 整数定数式の`i`／`n` input constraintを意味解析で検証し、両archの
        `%N` placeholderを即値へ展開して`int $imm8`を実バイト生成する回帰と、
        非定数入力を拒否する診断を追加
  - [x] i686の汎用`r`／`X` input constraintをECXへ決定的に割り当て、重複・
        clobber衝突を診断して`mov`の実バイト生成まで両archで回帰検証
  - [x] GCC互換の空output `::` 構文、`Nd` port constraintの即値／DX選択、
        `%bN`／`%wN`／`%kN` register modifier、`inb`／`inw`／`inl`／
        `outb`／`outw`／`outl`の実エンコード、およびmodifier付き`mov`の
        byte/word/dword encodingをi686/AMD64のC/C++で検証
  - [x] `rcc/intrin.h`／`x86intrin.h` のCPUID、RDTSC/RDTSCP、MSR、control
        register、I/O、fenceを受理だけにせず実x86命令へエンコードし、
        i686/AMD64のC/C++ヘッダコンパイルと生成バイトを回帰検証。C++の
        intrinsic vector型Itanium name manglingも同時に実装
  - [x] Avoid redeclaring `__m128d` and `__m128i` in `emmintrin.h` after
        `xmmintrin.h` supplies them; pass `test-intrin-header` for C and C++20
        on i686 and AMD64.
  - [x] GCC `g` input/output constraintは有効なGPR alternativeを決定的に
        選び、`=`／`+` outputの保存、input評価、衝突検査を通してlowerする。
        Cでi686/AMD64 byte・生成検証とx64実行、C++でx64生成byteを検証し、
        `test-inline-asm-execute`をproduction `test-ci`へ追加
  - [x] Support GCC `%qN` as an AMD64 64-bit general-register name in C/C++ inline
        asm templates; reject it on i686 and reject applying `%qN` to immediate
        operands. Verify exact
        `mov %rbx, %rax` bytes in
        C/C++, execute the generated C function, and cover both diagnostics in
        `test-inline-asm-validation`.
  - [x] Support GCC `%cN` constant formatting in i686/AMD64 C/C++ inline asm:
        emit integer constants without the target immediate prefix, reject
        register operands with an explicit diagnostic, and verify exact `int`
        bytes plus both-target negative cases in the inline-asm gates.
  - [x] Support GCC `%nN` constant formatting in i686/AMD64 C/C++ inline asm,
        including INT64_MIN-safe sign inversion, exact negative-immediate bytes,
        and explicit diagnostics for register operands.
  - [x] Support bounded i686 input-only `m` operands for direct automatic frame
        variables and parameters; lower EBP-relative `movl` loads. Verify exact
        instruction bytes, reject global/indirect i686 operands, and include
        i686 execution in the POSIX inline-asm execution gate.
  - [x] Add i686 inline-asm `=m`/`+m` outputs and indirect `m` operands with
        conflict-free address-register selection and correct output lvalue
        handling. Verify exact i686 encodings for indirect loads/stores,
        read-write memory, multiple memory operands, and x87/MXCSR environment
        forms; compile the `math.h`/`fenv.h` include path in C17/C++20 on both
        targets; and execute fenv plus indirect memory read/write tests on
        i686 and AMD64.
  - [x] Add AMD64 `m`, `=m`, and `+m` lowering for direct frame objects and
        computed lvalue addresses, with address-register selection that avoids
        operand assignments and clobbers. Extend memory/register `mov` widths,
        `addl` immediate memory updates, and the x87 environment/control/status
        plus MXCSR memory forms used by `fenv.h`. Verify exact AMD64 bytes,
        execute indirect loads/stores/read-write and multiple-memory templates,
        compile `fenv.h` in C17/C++20, and reject non-lvalue memory inputs.
  - [x] Exercise the bounded memory input through the C++20 frontend on i686;
        compile the i686 fixture and verify its exact EBP-relative `movl` bytes
        alongside the C and AMD64 C++ encoding gates.
  - [x] Encode the bounded i686 register-indirect/displacement `mov` load/store
        and `lea` forms, including ESP SIB and EBP zero-displacement cases, plus
        register `xor`/`test`, indirect `jmp`, and `pushl`/`popl`. Check exact
        bytes, run the memory/branch/indirect-jump fixture on the POSIX i686
        host gate, preserve naked assembly-owned entry/exit sequences, and keep
        i686-only addressing from being misencoded on AMD64.
  - [x] Resolve GNU numeric local labels and nearest `nf`/`nb` references within
        each inline-asm template. Exercise forward conditional/unconditional
        branches at runtime on i686 and compile a backward-reference regression.
  - [x] Preserve a generic inline-asm output value while computing its lvalue
        address; verify `=r` ECX assignment on i686 and AMD64 execution gates.
  - [x] Assign generic `=&r` outputs to a physical GPR distinct from all
        backend-assigned generic/fixed inputs, outputs, and clobbers. Verify
        exact i686/AMD64 C and AMD64 C++ encodings, execute both target-width C
        regressions, and diagnose impossible fixed-register overlap.
  - [x] Encode AT&T immediate-to-GPR `mov` for i686 8/16/32-bit and AMD64
        8/16/32/64-bit destinations, with signed/unsigned destination-width
        range checks. Verify exact C/C++ bytes, execute every width (including
        the AMD64 64-bit value), and reject an out-of-range byte immediate.

## Aquamarine shader frontend

- [ ] vector／matrix、interpolation、bounded loop、atomics／barrier、derivative／storage image
- [ ] optimization、source map、module linker、SPIR-V／DXIL import、backend code generation

## 6. bootstrap / quality gates

- [ ] frontend/sema/IR/pass/backend単体試験の体系化
- [ ] clang/gcc互換の全golden `.ro/.ra/.rin/.rll/.drv` corpusとfuzz corpus
  - [x] bounded C17/C++20 property corpusで両archの再生成一致と不正入力の
        明示`error:`診断をCI gateする
  - [x] RCC単体checkoutから実行できるbounded C17/C++20 golden manifestで、
        i686/AMD64の`.ro`、unsigned-v3`.rin`、`.rll`、`.drv`を2回再生成し、
        SHA-256をCIで固定検証する
  - [x] C17 atomic languageとbounded C++20 `typeid`のgolden caseを追加し、
        両archの`.ro/.rin/.rll/.drv`を反復生成してhash一致を確認、v3画像は
        `rinvalidate`にも通す
  - [x] RCC単体checkoutから実行できる決定的parser/compiler fuzz gateで、
        C17/C++20の有効変異と決定的に生成した式・aggregate・template・
        分岐・loop構文を両archで再現コンパイルし、無効変異のsignal／timeout／
        空診断／誤った成果物を拒否する。24 generated syntax trees、80 valid
        source/target pairs、16 invalid casesをnative Windowsで検証
  - [x] sanitizer CIに同じfuzz corpusをASan/UBSan instrumented rcc/rcc++で
        実行するstepを追加し、GCC/Clang matrix双方へ適用
- [ ] RinOS i686セルフホスト
- [ ] RinOS x86_64セルフホスト

## Host test recipe audit (2026-10-04)


## Optimizer continuation (2026-10-09, C++ inline definition identity)

- [ ] Broader call-graph/cost modeling, recursive and aggregate/exception
  inlining, and general loop transformations remain open.

## Native Windows bootstrap verification (2026-10-10)


The full current-working-tree `test-ci` run now covers those focused checks,
stage1 execution, and stage2 bootstrap; RinOS-native i686/x86_64 self-hosting
remains a separate open item.

## C++ regression follow-up (2026-10-10, dependent using and lookup diagnostics)

- [ ] Complete local-class template constructor/member ABI corner cases,
  full dependent lookup/overload resolution, and the broader C++20 conformance
  items above; this regression pass is not a C++20-completion claim.

## C++ regression follow-up (2026-10-10, function-template conversion ranking)

- [ ] Complete standard function-template partial ordering and conversion
  ranking, including reference/cv adjustments, packs, constraints, and less
  common conversion-sequence ties. This focused fix is not full conformance.

## C++ regression follow-up (2026-10-10, crossed function-template conversions)

- [ ] Extend conversion-sequence comparison beyond the current rank vector to
  identity/subsequence, qualification, reference binding, derived-to-base,
  user-defined conversion, and full template partial-ordering interactions.

## C++ regression follow-up (2026-10-10, exact-match qualification ranking)

- [ ] Complete standard conversion-sequence ordering, including proper
  subsequences, reference-binding refinements, derived-to-base and
  user-defined conversions, plus their interactions with packs, constraints,
  and template partial ordering. This focused qualification fix is not full
  overload-resolution conformance.

## C++ regression follow-up (2026-10-10, function-template user conversions)

- [ ] Complete standard conversion-sequence ordering, including proper
  subsequences, reference-binding refinements, derived-to-base conversions,
  UDC ties involving conversion-function selection, packs, constraints, and
  full function-template partial ordering. This fix is bounded, not full
  overload-resolution conformance.

## C++ regression follow-up (2026-10-10, conversion-function best candidate)

- [ ] Complete standard conversion-sequence ordering, including promotion
  distinctions, subsequences, reference binding, derived-to-base conversions,
  conversion-function ties, packs, constraints, and full partial ordering.
  This fix remains bounded and does not claim general conformance.

## C++ regression follow-up (2026-10-10, standard promotion after conversion)

- [ ] Continue implementing conversion-sequence subsequences, reference
  binding refinements, derived-to-base ordering, and full template candidate
  interactions; promotion support here is bounded.

## C++ regression follow-up (2026-10-10, qualification-subset ranking)

- [ ] Continue proper-subsequence ranking, reference-binding refinements,
  derived-to-base ordering, user-defined conversion ties, and complete
  function-template partial ordering.

## C++ regression follow-up (2026-10-10, reference-binding tie-break)

- [ ] Complete the remaining set of implicit-object conversion relationships.
- [ ] Continue proper-subsequence ranking, derived-to-base ordering,
  user-defined conversion ties, and complete function-template partial
  ordering.

## C++ regression follow-up (2026-10-10, pointer-to-void cv ranking)

- [ ] Continue general proper-subsequence ranking, reference-binding
  refinements, derived-to-base ordering, user-defined conversion ties, and full
  function-template partial ordering; this is a bounded pointer-conversion
  rule, not complete standard conversion-sequence conformance.

## C++ regression follow-up (2026-10-10, pointer-to-bool ranking coverage)

- [ ] Continue proper-subsequence ranking, derived-to-base ordering,
  user-defined conversion ties, and complete function-template partial
  ordering.

## C++ regression follow-up (2026-10-10, derived-to-base pointer ranking)

- [ ] Continue standard conversion ordering for pointer-to-member conversions,
  reference interactions, and general proper subsequences. This does not
  complete C++20 overload-resolution conformance.

## C++ regression follow-up (2026-10-18, class-by-value conversion ranking)

- [ ] Complete standard-conversion proper-subsequence ordering and its
  interactions with reference binding, user-defined conversions, constraints,
  packs, and full function-template partial ordering.

## C++ regression follow-up (2026-10-10, derived-to-base reference ranking)

- [ ] Continue proper-subsequence comparisons, pointer-to-member conversions,
  user-defined conversion ties, constraints, parameter packs, and full
  function-template partial ordering; these bounded ranking rules do not
  establish complete C++20 overload-resolution conformance.

## C++ regression follow-up (2026-10-10, member-pointer owner ranking)

- [ ] Extend ranking to other nested member-type shapes, member-function
  parameter/signature variations, and owner-path access-context ranking;
  proper subsequences and full template partial ordering also remain open.

## C++ regression follow-up (2026-10-14, member-pointer owner/cv ordering)


## C++ regression follow-up (2026-10-14, member-pointer access context)


## C++ regression follow-up (2026-10-10, ordinary derived-pointer ranking)

- [ ] Continue proper-subsequence ordering for other standard-conversion
  shapes with different conversion components; user-defined conversion ties
  and complete function-template partial ordering remain open.

## C++ regression follow-up (2026-10-10, fixed-enum promotion ranking)

- [ ] Extend conversion-sequence ordering to reference bindings and other
  promotion/conversion pairs; proper subsequences, user-defined conversion
  ties, and complete function-template partial ordering remain open.

## C++ regression follow-up (2026-10-10, pointer-to-bool overload ranking)

- [ ] Extend equal-rank standard-conversion ordering to other conversions and
  reference bindings; proper subsequences and user-defined conversion ties
  remain open.

## C++ regression follow-up (2026-10-10, noexcept function-pointer conversions)

- [ ] Complete remaining C++20 overload-resolution conformance.

## C++ regression follow-up (2026-10-10, reference qualification ranking)

- [ ] Complete remaining C++20 overload-resolution conformance; proper
  subsequences, user-defined conversion ties, implicit-object refinements, and
  full function-template partial ordering remain open.

## C++ regression follow-up (2026-10-10, cv-qualified derived-reference ranking)

- [ ] Continue proper-subsequence coverage for other standard conversion
  shapes, user-defined conversion ties, implicit-object refinements, and full
  function-template partial ordering; this derived-reference rule is bounded
  and does not complete overload-resolution conformance.

## C++ regression follow-up (2026-10-10, cv-qualified derived-pointer ranking)

- [ ] Continue proper-subsequence coverage for other standard conversion
  shapes, user-defined conversion ties, implicit-object refinements, and full
  function-template partial ordering; this pointer-ranking rule is bounded
  and does not complete overload-resolution conformance.

## C++ regression follow-up (2026-10-10, array-reference bound ranking)

- [ ] Continue proper-subsequence coverage for other standard-conversion
  shapes; user-defined conversion ties and complete function-template partial
  ordering remain open.

## C++ regression follow-up (2026-10-11, user-defined conversion reference binding)

- [ ] Complete member-template deduction and overload selection for remaining
      general dependent non-type expressions and template-template forms,
      expansions involving multiple distinct packs and other nested patterns,
      and remaining overload edge cases; support constructor templates,
      explicit specializations on class-template owners and for overloaded
      operators, inherited conversion templates, full C++20 constraint
      subsumption, and complex dependent Itanium ABI substitutions.
      Conversion target deduction and user-defined sequence ranking are
      specified in
      [`temp.deduct.conv`](https://timsong-cpp.github.io/cppwp/std20/temp.deduct.conv)
      and [`over.ics.rank`](https://timsong-cpp.github.io/cppwp/std20/over.ics.rank).

## RCC continuation (2026-10-11, SysV flexible-array ABI and native Clang tests)


## RLD scalability follow-up (2026-10-11, indexed linker state)


## RCC continuation (2026-10-11, pointer-to-array extent partial ordering)


## RCC continuation (2026-10-11, fixed non-type function pattern ordering)


## RCC continuation (2026-10-11, pointer-pack partial-ordering regressions)

- [ ] Continue general C++20 function-template partial ordering across
  transformed-template deduction, remaining pack shapes, dependent
  non-type/template-template parameters, constraints, and conversion ties.

## RCC continuation (2026-10-11, non-trailing function parameter packs)

- [ ] Extend function-pack deduction to remaining pack-expansion shapes and
  interactions with other deduction sources; full C++20 partial ordering and
  deduction remain incomplete.

## RCC continuation (2026-10-12, class-template-id type-pattern ordering)

- [ ] Continue general C++20 function-template partial ordering across
  remaining transformed-template shapes, packs, dependent non-type and
  template-template parameters, constraints, and conversion ties.

## RCC continuation (2026-10-12, class-template type packs in function ordering)

- [ ] Continue general C++20 function-template partial ordering across
  remaining transformed-template shapes, pack arities and placements,
  dependent non-type/template-template parameters, constraints, and ties.

## RCC continuation (2026-10-12, fixed non-type prefix with class type packs)

- [ ] Extend class-pack ordering to other dependent non-type expression forms,
  compound/repeated/mixed pack sources, and broader template-template pack
  signatures; full C++20 partial ordering, constraints, and conversion ties
  remain open.

## RCC continuation (2026-10-12, cv-sensitive template argument identity)

- [ ] Continue general C++20 function-template partial ordering across
  remaining transformed-template shapes, packs, dependent non-type and
  template-template parameters, constraints, and conversion ties.

## RCC continuation (2026-10-12, multi-argument class-pack ordering)

- [ ] Extend ordering beyond direct trailing type packs to compound/repeated or
  mixed pack sources, dependent non-type expressions beyond the fixed
  `sizeof(Type)` prefix implemented below, non-type/template-template packs,
  and interactions with constraints and conversion-sequence ties.

## RCC continuation (2026-10-12, dependent sizeof prefix with class type packs)

- [ ] Extend fixed dependent non-type ordering beyond `sizeof(Type)` and
  structurally matched arithmetic expressions to other expression shapes,
  non-type packs, and template-template packs; full C++20 partial ordering,
  constraints, and conversion ties remain open.

## RCC continuation (2026-10-12, arithmetic dependent-value class-pack ordering)

- [ ] Extend expression-tree ordering beyond the exercised arithmetic form to
  dependent calls/member expressions and other NTTP structural equivalence
  cases; non-type/template-template packs and full ordering remain open.

## RCC continuation (2026-10-12, dependent static-member value ordering)

- [ ] Continue dependent call/member expression forms beyond static constexpr
  values and the tested arithmetic compositions, plus NTTP/template-template
  packs and full partial ordering and constraints.

## RCC continuation (2026-10-12, arithmetic static-member value ordering)

- [ ] Extend beyond the tested static-member expression/call forms to other
  dependent calls and member expressions, structural NTTP equivalence,
  non-type/template-template packs, constraints, and full C++20 partial
  ordering.

## RCC continuation (2026-10-12, C/C++ UTF-8 literal character types)

- [ ] Continue auditing the remaining C++ character-literal and
  execution-character-set rules against GCC and the standard.

## RCC continuation (2026-10-12, UTF-8 character-literal escapes)

- [ ] Complete the remaining execution-character-set rules.

## RCC continuation (2026-10-13, UTF-8 UCN embedded NUL)

- [ ] Continue the remaining execution-character-set conformance.

## RCC continuation (2026-10-13, narrow-string UCN execution encoding)

- [ ] Continue auditing the remaining C++ character-literal and
  execution-character-set rules against GCC and the standard.

## RCC continuation (2026-10-13, ordinary multibyte character constants)

- [ ] Continue auditing other execution character sets and their remaining
  literal-conversion rules.

## RCC continuation (2026-10-14, wide/UTF-16/UTF-32 literal audit)

- [ ] Continue the broader execution-character-set and literal conformance
  audit; these bounded encoding tests do not establish full standard
  conformance.

## RCC continuation (2026-10-12, multiline macros and full production gate)

- [ ] Continue the remaining C++20 conformance, typed-SSA/backend coverage,
  optimizer, debug-info, and RinOS-native self-host items tracked above; this
  production-gate pass does not imply general C++20 completeness.

## RCC continuation (2026-10-12, sizeof-pack class-template ordering)

- [ ] Extend dependent non-type pack ordering beyond `sizeof...(Types)` and
  continue full C++20 function-template partial ordering, constraints, and
  conversion-sequence tie coverage.

## RCC continuation (2026-10-12, dependent constexpr member-call ordering)

- [ ] Extend beyond fixed integer arguments and the tested single remappable
  scalar function-template NTTP argument; variadic member sets, other
  receiver/member forms and return types, and general C++20
  partial ordering, constraints, and conversion-sequence ties remain open.

## RCC continuation (2026-10-12, constexpr member-call arguments)

- [ ] Extend the bounded integer-only dependent member-call evaluator to
  variadic overloads, NTTP packs, arbitrary dependent call expressions,
  inherited/non-static receiver forms, and broader C++20 conversions and
  partial ordering.

## RCC continuation (2026-10-12, CI coverage re-audit)

- [ ] Extend the unified ordinary/member-template overload set to variadic
  overloads, NTTP packs, non-integer arguments/conversions, inherited and
  non-static receiver forms, and the remaining C++20 partial-ordering rules.

## RCC continuation (2026-10-13, mixed dependent member-call overloads)

- [ ] Continue with variadic/NTTP-pack calls, non-integer conversions,
  non-integer explicit arguments or selected conversions, inherited and
  non-static receiver lookup, broader dependent expressions, and remaining
  C++20 overload-ranking rules.

## RCC continuation (2026-10-13, non-integer overload competitors)

- [ ] Continue with non-integer explicit arguments and selected conversions,
  variadic/NTTP-pack calls, multiple-base/using inherited lookup, non-static
  receiver lookup, broader dependent expressions, and remaining C++20
  overload-ranking rules.

## RCC continuation (2026-10-13, inherited static member calls)

- [ ] Continue with non-integer explicit arguments/selected conversions,
  variadic/NTTP-pack calls, broader dependent expressions, and remaining C++20
  overload-ranking rules.

## RCC continuation (2026-10-13, inherited member-function templates)

- [ ] Continue with non-integer explicit arguments/selected conversions,
  variadic/NTTP-pack calls, broader dependent expressions, and remaining C++20
  overload-ranking rules.

## RCC continuation (2026-10-13, inherited non-static member-template receivers)

- [ ] Continue with non-integer explicit arguments/selected conversions,
  variadic/NTTP-pack calls, broader dependent expressions, and remaining C++20
  overload-ranking rules.

## RCC continuation (2026-10-13, arithmetic function return conversions)

- [ ] Continue broader non-integer explicit-argument deduction/conversion,
  variadic and NTTP-pack overloads, dependent expressions, and remaining C++20
  overload-ranking rules.

## RCC continuation (2026-10-13, floating arguments in dependent member calls)

- [ ] Continue with variadic/NTTP-pack dependent calls, wider argument
  conversions and expressions, and remaining C++20 overload-ranking rules.

## RCC continuation (2026-10-13, floating constexpr call arguments)

- [ ] Continue variadic/NTTP-pack dependent calls, broader arithmetic
  conversions and expressions, and remaining C++20 overload-ranking rules.

## RCC continuation (2026-10-13, dependent non-type pack member calls)

- [ ] Continue broader variadic/NTTP-pack dependent calls, expressions, and
  remaining C++20 overload-ranking rules.

## RCC continuation (2026-10-13, parenthesized NTTP pack expressions)

- [ ] Continue broader expression-pack patterns, interactions between
  multiple expansions, and remaining C++20 overload-ranking rules.

## RCC continuation (2026-10-13, C-style variadic member overload ranking)

- [ ] Continue with NTTP packs, broader dependent expressions and conversions,
  inherited/non-static receiver cases, and remaining C++20 overload-ranking
  rules.

## RCC continuation (2026-10-13, C-style variadic function templates)

- [ ] Continue remaining C++20 overload-ordering rules.

## RCC continuation (2026-10-13, variadic constexpr member templates)


## RCC continuation (2026-10-13, mixed free-function template overloads)

- [ ] Continue remaining C++20 overload-ordering rules.

## RCC continuation (2026-10-13, free-function template ADL)

- [ ] Continue remaining C++20 overload-ordering rules.

## RCC continuation (2026-10-13, optimized inline debug identity and Clang bootstrap)

- [ ] Continue the broader incomplete DWARF/unwind, optimization, and C++20
  conformance work; this gate pass does not imply full language conformance.

## GCC production gate rerun (2026-10-13)


## SysV 64-byte variadic aggregate arguments (2026-10-13)


## RCC continuation (2026-10-14, verified fallback DWARF ranges)


## RCC continuation (2026-10-14, constexpr aggregate ellipsis arguments)


## RCC continuation (2026-10-14, unwind relocation and FDE width)


## RCC continuation (2026-10-14, dependent C++20 conditional explicit)


## RCC continuation (2026-10-14, C++ variadic enum promotions)


## RCC continuation (2026-10-14, variadic aggregate register rollback)

- [ ] Continue additional ABI classes/register-overflow combinations and
  remaining C++20 overload-ordering rules.

## RCC continuation (2026-10-14, disjunctive C++20 constraint subsumption)

- [ ] Continue constraint subsumption, dependent expressions, and the other
  open C++20 overload-ordering cases.

## RCC continuation (2026-10-14, equivalent C++20 constraint ambiguity)

- [ ] Continue constraint subsumption and remaining C++20 overload ordering.

## RCC continuation (2026-10-14, compound type-pack partial ordering)

- [ ] Extend ordering to other dependent non-type expression forms,
  non-type/template-template packs, further compound/mixed pack sources, and
  their interactions with constraints and conversion-sequence ties.

## RCC continuation (2026-10-14, dependent alias-template scalar NTTP types)

- [ ] Extend dependent alias-pack forwarding to constrained alias templates
  and multiple distinct source packs; implement template-template alias packs,
  deeper owner/alias chains,
  pointer/reference/member-pointer declared types with non-integral NTTP
  values, and broader type-directed grammar.

## RCC continuation (2026-10-14, integral and enum alias value packs)

- [ ] Extend alias value-pack support to multiple distinct source packs,
  template-template packs, and non-integral structural NTTP types.

## RCC continuation (2026-10-14, constrained alias value packs)

- [ ] Extend constrained aliases to multiple distinct source packs;
  template-template packs, wider transformations, and non-integral structural
  NTTP packs remain open.

## RCC continuation (2026-10-14, constrained alias value-pack folds)

- [ ] Extend constrained alias packs to multiple distinct source packs,
  template-template packs, wider transformed expression trees, and
  non-integral structural NTTP types.

## RCC continuation (2026-10-14, nested arithmetic alias value-pack expansions)

- [ ] Cover deeper dependent-owner chains and remaining transformed-expression
  operator combinations.

## RCC continuation (2026-10-14, bitwise and conditional alias pack transforms)

- [ ] Extend expression coverage through deeper dependent-owner chains and
  remaining operator combinations.

## RCC continuation (2026-10-14, dependent owner with constrained alias packs)

- [ ] Extend this coverage through deeper dependent-owner/alias chains and
  other source-pack combinations.

## RCC continuation (2026-10-14, zipped nested alias source packs)

- [ ] Extend multiple-source-pack expansion coverage to additional pack kinds
  and deeper dependent-owner/alias chains; template-template packs and
  non-integral structural NTTP packs remain open.

## RCC continuation (2026-10-14, mixed nested alias type/value packs)

- [ ] Extend to structural non-integral NTTP packs, deeper dependent-owner/
  alias chains, and additional cross-kind pack combinations.

## RCC continuation (2026-10-14, alias template-template packs)

- [ ] Continue additional and deeper dependent-owner/cross-kind pack
  combinations.

## RCC continuation (2026-10-14, nested template-template signatures)

- [ ] Expand deeper dependent-owner/cross-kind pack coverage. Representative
      structural non-integral owner packs are covered by the dedicated owner
      structural-value-pack target.

## RCC continuation (2026-10-14, alias-template owners of nested aliases)

- [ ] Extend deeper multi-source-pack coverage to remaining cross-kind
  dependent-owner patterns.
- [ ] Extend deeper cross-kind dependent-owner combinations.
- [ ] Add further structural NTTP combinations specifically inside nested
      template-template signatures.

## RCC continuation (2026-10-14, forwarded dependent template-template packs)

- [ ] Continue with `Outer<T>::Inner<U>` nested class-template owners,
  structural non-integral NTTP packs, and deeper/cross-kind dependent-owner
  expansions. Defaults and constraints in nested template-template signatures
  also remain open.

## RCC continuation (2026-10-14, nested class templates on concrete owners)


## RCC continuation (2026-10-14, nested templates on concrete template owners)

- [ ] Extend nested member specialization matching to dependent and outer
  class-template-specialization owners; structural NTTP owner packs remain
  open.

## RCC continuation (2026-10-15, dependent nested class-template owners)


## RCC continuation (2026-10-15, dependent nested class-template owner chains)

- [ ] Non-null pointer-valued members and remaining standard-valid explicit
  member-specialization forms remain open.

## RCC continuation (2026-10-16, concrete-owner nested explicit specialization)

- [ ] Other standard-valid member-specialization forms and non-null structural
  pointer-valued NTTP members remain open.

## RCC continuation (2026-10-15, explicit nested specialization on a partial owner)

- [ ] Other standard-valid nested member-specialization forms and non-null
      structural pointer NTTP values remain open.

## RCC continuation (2026-10-15, enum structural NTTP nested owners)

- [ ] Non-null pointer-valued members, additional dependent owner-head
  patterns, and remaining standard-valid explicit member specializations on
  these owner shapes remain open.

## RCC continuation (2026-10-15, null pointer structural NTTP members)

- [ ] Non-null pointer-valued members and remaining standard-valid explicit
  member specializations on these owner shapes remain open.

## RCC continuation (2026-10-15, reordered structural NTTP owner heads)

- [ ] Non-null pointer-valued members and remaining standard-valid explicit
  member specializations remain open.

## RCC continuation (2026-10-15, empty structural NTTP values)

- [ ] Non-null pointer-valued members and remaining standard-valid explicit
  member-specialization forms remain open.

## RCC continuation (2026-10-15, multi-member structural NTTP values)

- [ ] Non-null pointer-valued members and remaining standard-valid explicit
  member-specialization forms remain open.

## RCC continuation (2026-10-15, nested structural NTTP values)

- [ ] Non-null pointer-valued members and remaining standard-valid explicit
  member-specialization forms remain open.

## RCC continuation (2026-10-16, multi-level nested explicit specialization)


## RCC continuation (2026-10-16, three-level nested explicit specialization)


## RCC continuation (2026-10-16, four-level nested explicit specialization)

- [ ] Non-null structural pointer NTTP values remain open.

## RCC continuation (2026-10-16, partial specialization through nested partial owners)

- [ ] Additional dependent owner forms and non-null structural pointer NTTP
  values remain open.

## RCC continuation (2026-10-16, deeper nested partial owner chain)

- [ ] Additional dependent owner forms and non-null structural pointer NTTP
  values remain open.

## RCC continuation (2026-10-16, explicit member specialization below a specialized intermediate owner)

- [ ] Non-null structural pointer NTTP values remain open.

## RCC continuation (2026-10-16, five-level nested explicit specialization)

- [ ] Explicit-specialization chains deeper than seven nested levels and
  non-null structural pointer NTTP values remain open.

## RCC continuation (2026-10-16, deep specialization below a specialized intermediate owner)

- [ ] Explicit-specialization chains deeper than seven nested levels and
  non-null structural pointer NTTP values remain open.

## RCC continuation (2026-10-16, five nested partial-owner levels)

- [ ] Additional dependent owner forms, explicit-specialization chains deeper
  than six nested levels, and non-null structural pointer NTTP values remain
  open.

## RCC continuation (2026-10-16, mixed type/value nested partial owners)

- [ ] Other dependent owner patterns (including expression, array/reference,
  and template-template forms) and non-null structural pointer NTTP values
  remain open.

## RCC continuation (2026-10-16, nested owner partial ordering)

- [ ] Other dependent owner patterns (including expression, array/reference,
  and template-template forms) and non-null structural pointer NTTP values
  remain open.

## RCC continuation (2026-10-16, array type-id nested partial owners)

- [ ] Additional dependent array-bound expressions beyond the verified `+`,
  `*`, `<<`, signed `>>`, conditional-comparison, and logical short-circuit
  forms;
  reference/array-reference and
  template-template owner forms, non-null structural pointer NTTP values, and
  explicit owner-specialization chains deeper than seven levels remain open.

## RCC continuation (2026-10-16, reference-to-array nested partial owners)

- [ ] Other reference type-id combinations, additional dependent array-bound
  expressions beyond the verified arithmetic (including signed `>>`),
  conditional, and logical short-circuit forms,
  template-template owners, non-null structural pointer NTTP values, and
  explicit owner-specialization chains deeper than seven levels remain open.

## RCC continuation (2026-10-16, rvalue-reference-to-array nested partial owners)

- [ ] Other reference type-id combinations, additional dependent array-bound
  expressions beyond the verified arithmetic (including signed `>>`),
  conditional, and logical short-circuit forms,
  template-template owners, non-null structural pointer NTTP values, and
  explicit owner-specialization chains deeper than seven levels remain open.

## RCC continuation (2026-10-16, six-level nested explicit specialization)

- [ ] Explicit-specialization chains deeper than seven nested levels and
  non-null structural pointer NTTP values remain open.

## RCC continuation (2026-10-16, dependent array-bound nested partial owners)

- [ ] Additional dependent array-bound operators/forms beyond the verified
  addition, multiplication, left-shift, signed right-shift, conditional-
  comparison, and logical short-circuit cases,
  other reference type-id and template-template owner forms, non-null
  structural pointer NTTP values, and explicit owner-specialization chains
  deeper than seven levels remain open.

## RCC continuation (2026-10-16, signed right-shift in dependent array bounds)

- [ ] Additional dependent array-bound operators beyond the verified
  addition, multiplication, left-shift, signed right-shift, conditional-
  comparison, and logical short-circuit cases, other reference type-id and
  template-template owner forms, non-null structural pointer NTTP values, and
  explicit owner-specialization chains deeper than seven levels remain open.

## RCC continuation (2026-10-16, seven-level nested explicit specialization)

- [ ] Explicit-specialization chains deeper than twelve nested levels and
  non-null structural pointer NTTP values remain open.

## RCC continuation (2026-10-16, eight-level nested explicit specialization)

- [ ] Chains deeper than twelve levels and non-null structural pointer NTTP
  values remain open.

## RCC continuation (2026-10-16, logical short-circuit in dependent array bounds)

- [ ] Other dependent array-bound expression operators, type-conversion and
  overflow-diagnostic cases, non-null structural pointer NTTP values, and
  explicit-specialization chains deeper than twelve nested levels remain open.

## RCC continuation (2026-10-16, checked arithmetic in dependent array bounds)

- [ ] Cover unsigned conversions outside the evaluator's signed 64-bit range
  plus floating casts; non-null structural pointer NTTP values and
  explicit-specialization chains deeper than twelve nested levels remain open.

## RCC continuation (2026-10-16, narrowing casts in dependent array bounds)

- [ ] Cover unsigned conversions outside the evaluator's signed 64-bit range
  and floating casts; non-null structural pointer NTTP values and
  specialization chains deeper than twelve nested levels remain open.

## RCC continuation (2026-10-16, nine-level nested explicit specialization)

- [ ] Chains deeper than twelve levels and non-null structural pointer NTTP
  values remain open.

## RCC continuation (2026-10-16, dependent array-bound overflow diagnostics)

- [ ] Unsigned conversions outside the evaluator's signed 64-bit range,
  floating casts, non-null structural pointer NTTP values, specialization
  chains deeper than twelve levels, and overflow contexts outside this array-
  bound substitution path remain open.

## RCC continuation (2026-10-16, unsigned-64 dependent array bounds)

- [ ] Other direct unsigned non-type template argument types and conversion
      forms above `INT64_MAX`, floating casts, non-null structural pointer
      NTTP values, and overflow contexts outside dependent array-bound
      substitution remain open.

## RCC continuation (2026-10-16, direct unsigned-64 template arguments)

- [ ] Other direct unsigned argument types/conversion forms above
      `INT64_MAX`, floating casts, and unsigned constant-expression contexts
      outside dependent array-bound substitution remain open.

## RCC continuation (2026-10-16, ten-level nested explicit specialization)

- [ ] Chains deeper than twelve levels and non-null structural pointer NTTP
  values remain open.

## RCC continuation (2026-10-16, unsigned-64 template expression operations)

- [ ] Other unsigned argument types/conversion paths and constant-expression
      contexts outside dependent array bounds remain open; non-null structural
      pointer NTTP values and specialization chains deeper than twelve levels also
      remain open.

## RCC continuation (2026-10-16, floating conversions in dependent array bounds)

- [ ] Extend floating constant evaluation and conversion coverage to other
  constant-expression contexts; structural pointer NTTP values and
  specialization chains deeper than twelve levels remain open.

## RCC continuation (2026-10-16, dependent signed shift validation)

- [ ] Other constant-expression contexts, non-null structural pointer NTTP
      values, and specialization chains deeper than twelve levels remain open.

## RCC continuation (2026-10-16, Linux CI nested-class coverage)


## RCC continuation (2026-10-16, twelve-level nested explicit specialization)

- [ ] Chains deeper than twelve levels and non-null structural pointer NTTP
      values remain open.

## RCC continuation (2026-10-16, structural pointer NTTP values)

- [ ] Additional pointer constant-expression forms, function-pointer
      conversion cases, and reference members remain open.

## RCC continuation (2026-10-16, computed structural pointer NTTP expressions)

- [ ] Additional pointer constant-expression forms and function-pointer
      conversion cases remain open.

## RCC continuation (2026-10-16, structural data-member-pointer NTTP values)

- [ ] Additional standard-valid structural class NTTP forms remain open.

## RCC continuation (2026-10-16, structural pointer subobject offsets)

- [ ] Extend compiler-to-compiler comparisons to computed pointer expressions
  GCC rejects (including some flat-array and aggregate-member pointer
  arithmetic); Itanium ABI issue #47 remains open.

## RCC continuation (2026-10-16, selected null pointer conditions and 13-level chains)

- [ ] Deeper specialization chains and the other structural pointer forms
  listed above remain open.

## RCC continuation (2026-10-16, structural member-function-pointer NTTP values)

- [ ] Other standard-valid structural class NTTP forms remain open.

## RCC continuation (2026-10-16, multiple structural member-pointer NTTP leaves)

- [ ] Other standard-valid structural class NTTP forms remain open.

## RCC continuation (2026-10-16, structural class NTTP reference members)

- [ ] Other standard-valid structural class NTTP forms remain open.

## RCC continuation (2026-10-16, structural NTTP function references)

- [ ] Other standard-valid structural class NTTP forms remain open.

## RCC continuation (2026-10-16, structural NTTP array references)

- [ ] Other standard-valid structural class NTTP forms remain open.

## RCC continuation (2026-10-16, pointer-bearing structural NTTP packs)

- [ ] Other structural NTTP pack member shapes and additional multi-pack
      expression expansions remain open.

## RCC continuation (2026-10-16, structural NTTP bit-fields)


## RCC continuation (2026-10-16, structural NTTP nullptr members)

- [ ] Other standard-valid structural class member types remain open.

## RCC continuation (2026-10-16, structural NTTP floating members)

- [ ] Non-finite values, extended precision/rounding cases beyond the current
      RinOS binary64 `long double` ABI, and broader floating constant-expression
      conversions remain open.
  - [x] Execute long-double call/return, variadic retrieval, and binary64
        tie-to-even constant rounding with the legacy backend for C17 and C++20
        on i686 and AMD64. Verified-backend C17/C++20 objects compile for both
        targets; verified runtime execution remains open.

## RCC continuation (2026-10-16, non-final class-template-id pack expansions)

- [ ] Broader C++20 partial-ordering cases remain open.

## RCC continuation (2026-10-17, independent function-template packs)

- [ ] Broader C++20 partial-ordering cases remain open.

## RCC continuation (2026-10-17, class template-template pack ordering)

- [ ] Broader C++20 partial-ordering cases remain open.

## RCC continuation (2026-10-17, dependent template-template ABI names)

- [ ] Broader Itanium substitution cases and C++20 partial-ordering remain
      open. No push or parent RCC gitlink update was made.

## RCC continuation (2026-10-17, TLS ABI and deterministic image goldens)

- [ ] Broader C++20 partial ordering, optimizer profitability, and remaining
      language/ABI gaps remain open. Do not push or change the parent RCC
      gitlink without an explicit request.

## RCC continuation (2026-10-17, array/function decay to bool)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, dependent template-template pack mangling)

- [ ] Other dependent template-template pack and ABI substitution cases remain
      open.

## RCC continuation (2026-10-17, conversion-function result to bool)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, converted pointer references)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, arithmetic conversion references)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, member-pointer conversion references)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, pointer-to-void reference overload ordering)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, member-pointer reference template ordering)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, member-pointer reference cv ordering)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, nested array member-pointer qualification)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, nested ordinary-pointer qualification)

- [ ] Other multi-step standard conversions, remaining cv/reference binding
      shapes, and general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-17, native Windows CI coverage)

- [ ] Record a successful hosted GitHub Actions run for `native-windows-cmd`;
      local Windows results do not verify the hosted runner setup.

## RCC continuation (2026-10-17, native Windows optimizer gate)

- [ ] Record a successful hosted GitHub Actions run after this workflow change.

## RCC continuation (2026-10-17, defaults after explicit non-final packs)

- [ ] Other function-pack shapes, deduction sources, default-dependency
      interactions, and broader C++20 partial-ordering gaps remain open.

## RCC continuation (2026-10-17, pack-dependent nested default types)

- [ ] Deeper nested paths, non-type conversion edge cases, and mixed/multiple
      pack default interactions remain open; see the follow-up below for the
      verified type and non-type partial-specialization cases.

## RCC continuation (2026-10-17, variadic class partial specialization in dependent defaults)

- [ ] Other template-template partial-specialization patterns, broader nested
      paths, dependent non-type conversions, and mixed multi-source pack
      patterns remain open.

## RCC continuation (2026-10-17, mixed fixed/pack class partial specializations)

- [ ] Multiple and mixed-kind pack expansions, dependent non-type/template-
      template expansions, and broader partial-ordering edge cases between
      pack patterns remain open.

## RCC continuation (2026-10-17, class partial-specialization pack ordering)

- [ ] Crossed constraints, unequal expansion structure, and non-type or
      template-template pack partial-ordering cases remain open.


## RCC continuation (2026-10-17, constrained class-pack partial ordering)

- [ ] Constraint ordering across non-equivalent patterns, crossed constraints,
      and non-type/template-template pack patterns remain open.

## RCC continuation (2026-10-17, function constraint-order parameter guards)

- [ ] Broader class/enum ADL and imported function-template overloads remain
      open. Other compound outer non-type forms, deeper paths through dependent
      intermediate aliases, and additional C++20 function partial-ordering
      cases also remain open.

## RCC continuation (2026-10-18, namespace using-directive type ambiguity)


## RCC continuation (2026-10-18, dependent function parameter pack shapes)

- [ ] Other dependent function parameter pack forms, additional structural
      non-type member layouts, and uninstantiated dependent alias/template-
      definition DIEs remain open.

## RCC continuation (2026-10-18, nested structural multi-pack folds)

- [ ] Other nested dependent pack sources, additional structural NTTP member
      layouts, and broader ABI substitution interactions remain open.

## RCC continuation (2026-10-18, integral arrays in structural NTTP packs)


## RCC continuation (2026-10-18, floating arrays in structural NTTP packs)


## RCC continuation (2026-10-18, nested structural-class arrays in NTTPs)


## RCC continuation (2026-10-18, multidimensional scalar arrays in NTTPs)


## RCC continuation (2026-10-18, native Windows CI re-audit)

- [ ] Record a successful hosted GitHub Actions run; local Windows execution
      does not verify hosted-runner setup.

## RCC continuation (2026-10-18, verified backend CI gate)

- [ ] Verify the hosted Windows job completes the aggregate; a local dry-run
      does not replace execution with the provisioned CI toolchain.

## RCC continuation (2026-10-18, pointer arrays in structural NTTPs)


## RCC continuation (2026-10-18, member-pointer arrays in structural NTTPs)


## RCC continuation (2026-10-18, multidimensional structural-class arrays in NTTPs)


## RCC continuation (2026-10-18, bounded local mutable callback inlining)

- [ ] General alias analysis, mutable callback writes, and aliased or
      cross-function callback target sets remain open. A later bounded
      dispatch item covers proven local fixed-array targets.

## RCC continuation (2026-10-18, uniform-target dynamic local callback arrays)

- [ ] General alias analysis, mutable array writes, and callback target sets
      involving aliases or cross-function dataflow remain open. Proven local
      fixed-array heterogeneous dispatch is covered below.

## RCC continuation (2026-10-18, nullptr conversion-sequence rank)


## RCC continuation (2026-10-18, native Windows production regression gate)

- [ ] Verify the hosted GitHub Actions Windows job; local execution does not
      establish hosted-runner setup or status.

## RCC continuation (2026-10-18, function-reference conversion decay)

- [ ] Other multi-step standard conversions, reference-binding shapes, and
      general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-18, array-reference conversion decay)


## RCC continuation (2026-10-18, user-conversion pointer target ranking)

- [ ] Other multi-step standard conversions, reference-binding shapes, and
      general C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-18, C17 generic selection qualifiers)

- [ ] Broader C17 qualifier/effective-type conformance remains open.

## RCC continuation (2026-10-18, generic variably modified associations)

- [ ] Broader C17 qualifier/effective-type conformance remains open.

## RCC continuation (2026-10-18, static-reference debug-frame coverage)


## RCC continuation (2026-10-18, native-Windows verified-backend gate)

- [ ] A successful hosted GitHub Actions run remains required to verify the
      UCRT64 package/install and hosted Windows environment.

## RCC continuation (2026-10-18, cleanup for `for`-initializer objects)

- [ ] Throwing initialization/unwind, partial construction, unsupported VLA
      forms and their interaction with cleanup, `goto` into a protected object
      lifetime, and other cleanup-plan forms remain open. Gotos that leave
      initialized automatic-object scopes are covered by the continuation below.

## RCC continuation (2026-10-18, automatic cleanup on `goto` exits)

- [ ] Throwing cleanup/unwind, partial construction, unsupported VLA forms or
      their interaction with cleanup, and other cleanup-plan shapes remain open.

## RCC continuation (2026-10-18, i686 wide-scalar goto/label state)


## RCC continuation (2026-10-18, same-target local callback reassignment)

- [ ] General local callback dataflow, alias analysis, and indirect-call target
      sets across distinct functions remain open.

## RCC continuation (2026-10-18, const dependent-alias reference packs)

- [ ] Other dependent pack forms and structural non-integral NTTP packs remain
      open.

## RCC continuation (2026-10-18, floating structural NTTP packs)

- [ ] Other dependent pack forms, additional structural member layouts,
      non-finite/extended-precision values, and uninstantiated dependent alias
      or template-definition DIEs remain open.

## RCC continuation (2026-10-18, nullptr arrays in structural NTTP packs)

- [ ] Other structural member layouts, dependent pack forms, non-finite or
      extended-precision values, and uninstantiated dependent alias/template
      definition DIEs remain open.

## RCC continuation (2026-10-19, bounded heterogeneous callback-array dispatch)

- [ ] General alias analysis, mutable callback writes, and target sets that
      require interprocedural or nonlocal dataflow remain open.

## RCC continuation (2026-10-19, function-pointer parameter optimizer guard)


## RCC continuation (2026-10-20, bounded local callback copy chains)

- [ ] Chains beyond the bound, reaching-value propagation for assignment
      copies, aliased callback arrays, and cross-function target propagation
      remain open.

## RCC continuation (2026-10-20, callback copies from reaching local facts)

- [ ] Compound/conditional assignment-copy forms, callback-array elements,
      and cross-function target sets remain open.

## RCC continuation (2026-10-20, callback facts through pointer assignments)

- [ ] Divergent conditional target sets, callback-array element dataflow,
      alias writes, and cross-function target sets remain open.

## RCC continuation (2026-10-20, uniform conditional callback targets)

- [ ] General finite target-set dispatch for conditional callback values,
      callback-array element dataflow, alias writes, and cross-function target
      sets remain open.

## RCC continuation (2026-10-19, callback-array alias safety)

- [ ] General callback alias analysis, mutable-array dataflow, and target sets
      spanning multiple functions remain open.

## RCC continuation (2026-10-19, wide-scalar goto inside loops)

- [ ] Remaining typed-SSA VLA gaps include aggregate initialization/copy forms
      beyond the covered fixed-local, VLA-element, nested-structure, and
      designated-literal cases; atomic operations/types beyond the scalar and
      fixed-size-pointer fetch-add subset; C++ class lifetime hooks; and broader
      cleanup/unwind plus goto/loop-edge combinations.

## RCC continuation (2026-10-19, inherited conversion-function ranking)

- [ ] Other conversion-sequence ties, ref-qualified inheritance combinations,
      and full C++20 overload-resolution conformance remain open.

## RCC continuation (2026-10-20, plain aggregate typed-SSA VLA elements)

- [ ] Additional VLA aggregate initialization/copy forms, typed-SSA atomic
      operations/types beyond the scalar and fixed-size-pointer fetch-add
      subset, C++ class lifetime lowering, and cleanup/unwind/control-flow
      interactions remain open.
  - [x] Lower supported scalar-width integer `_Atomic` VLA prefix/postfix increment/decrement,
        `+=`, `-=`, `*=`, `/=`, `%=`, `&=`, `|=`, `^=`, `<<=`, and `>>=` in
        typed SSA. Implement RMW forms without a direct x86 operation as
        compare-exchange retry loops; cover promoted signed 8/16-bit operands,
        unsigned narrow-result truncation, chained bitwise updates, signed
        division/remainder, and signed/unsigned shifts. Verify both scalar and
        pointer-to-VLA functions emit with zero fallback for i686/AMD64 at
        `-O0`/`-O2`; execute the x64 objects.

## RCC continuation (2026-10-20, typed-SSA multidimensional runtime-bound VLAs)

- [ ] Aggregate initialization/copy forms beyond the fixed-local/element
      assignments verified below, typed-SSA atomic operations and additional
      atomic VLA types beyond the scalar and fixed-size-pointer fetch-add
      subset, plus broader cleanup/unwind and control-flow interactions,
      remain open.

## RCC continuation (2026-10-20, volatile scalar typed-SSA VLA elements)

- [ ] Remaining VLA aggregate initialization/copy forms, typed-SSA atomic
      operations/types beyond the scalar and fixed-size-pointer fetch-add
      subset, C++ class lifetime, and cleanup/unwind/control-flow interactions
      remain open.

## RCC continuation (2026-10-20, typed-SSA VLA aggregate copies)

- [ ] Additional aggregate initialization/copy forms, typed-SSA atomic
      operations/types beyond the scalar and fixed-size-pointer fetch-add
      subset, C++ class lifetime, and cleanup/unwind/control-flow interactions
      remain open.

## RCC continuation (2026-10-19, nested virtual-base class-array initialization)

- [ ] Potentially-throwing intermediate virtual-base destructors,
      user-defined subobject constructors beyond the validated subset, and
      throwing DMI construction/unwind remain open.

## RCC continuation (2026-10-19, constexpr conditional result conversions)


## RCC continuation (2026-10-19, unsigned constexpr call folding)


## RCC continuation (2026-10-19, direct unsigned constexpr expressions)


## RCC continuation (2026-10-19, cv-qualified derived-pointer ranking)

- [ ] Other conversion-sequence ties, ref-qualified inheritance combinations,
      and full C++20 overload-resolution conformance remain open.

## RCC continuation (2026-10-19, signed constexpr overflow)

- [ ] Broader C++20 constant-evaluation coverage, including remaining pointer,
      floating-point, and aggregate edge cases, remains open.

## RCC continuation (2026-10-19, constexpr array-to-pointer decay)

- [ ] Remaining constexpr pointer-provenance, floating-point, and aggregate
      edge cases remain open.

## RCC continuation (2026-10-19, constexpr nested-array decay)

- [ ] Broader constexpr pointer provenance and floating/aggregate cases remain
      open.

## RCC continuation (2026-10-19, inherited conversion object ranking)

- [ ] Other conversion-sequence ties, ref-qualified inheritance combinations,
      and full C++20 overload-resolution conformance remain open.

## RCC continuation (2026-10-20, zero-valued local constructor operand)

- [ ] General constructor bodies, copy construction, full-expression cleanup
      outside call arguments, and exception/unwind interactions beyond the
      direct same-type automatic reference-temporary case remain open.

## RCC continuation (2026-10-20, verified direct-base construction)

- [ ] Virtual/inherited bases, potentially-throwing base constructors,
      partial-construction unwind outside the verified direct class-member
      path for automatic reference-bound prvalues, general constructor bodies,
      and full-expression cleanup outside call arguments remain open. Trivial
      non-virtual base/member copy construction is tracked in the copy section
      below.

## RCC continuation (2026-10-20, verified trivial C++ copy construction)

- [ ] Copy construction involving virtual bases, union subobjects, or
      user-defined nontrivial copy constructors, plus general constructor
      bodies and full-expression cleanup outside call arguments, remains open.

## RCC continuation (2026-10-20, pure constructor member expressions)

- [ ] Potentially-throwing or indirect calls, calls with temporary-producing
      arguments, parameter assignments/increments, non-scalar/class-valued
      member initializers, arbitrary constructor bodies, nontrivial copy
      constructors, and full-expression cleanup beyond supported call
      arguments remain open.

## RCC continuation (2026-10-20, inline floating parameter constants)

- [ ] Floating conversions beyond the bounded cases tracked below, folded
      expressions, mutable parameter locations, and general optimized
      inline-variable location tracking remain open.

## RCC continuation (2026-10-20, inline floating parameter conversions)

- [ ] Long-double conversions, nonconstant floating expressions beyond
      same-type frame-backed identifiers, dynamic pointer values, symbolic
      addresses outside the supported direct
      global/static-data and function-address forms, additional C/C++ enum
      conversions, nonliteral enum-value attribution, mutable parameter
      locations, and general optimized inline-variable tracking remain open.

## RCC continuation (2026-10-20, out-of-range signed inline values)

- [ ] Other implementation-defined integer conversions, nonliteral folded
      arguments, dynamic pointer values and symbolic addresses outside the
      supported direct global/static-data and function-address forms, additional
      C/C++ enum conversions, nonliteral enum-value attribution, mutable
      parameter locations, and general optimized inline-variable tracking
      remain open.

## RCC continuation (2026-10-20, inline floating constant expressions)

- [ ] Dynamic floating arguments, long-double support, dynamic pointer values
      and symbolic addresses outside the supported direct global/static-data
      and function-address forms, additional C/C++ enum conversions,
      nonliteral enum-value attribution, mutable parameter locations, and
      optimized inline-variable location tracking remain open.

## RCC continuation (2026-10-20, inline null-pointer parameter values)

- [ ] Symbolic pointer expressions beyond direct addresses of defined
      global/static data or defined functions, dynamic source expressions
      beyond supported global/static and frame-backed identifiers, and full
      optimized register/piece tracking remain open.

## RCC continuation (2026-10-20, bounded inline enum parameter conversions)

- [ ] Other C++ enum conversions, nonconstant parameter locations, and
      optimized register/piece tracking remain open.

## RCC continuation (2026-10-20, C++ nullptr inline conversion)

- [ ] Symbolic pointer expressions beyond direct addresses of defined
      global/static data or defined functions, dynamic pointer locations, and
      full optimized register/piece tracking remain open.

## RCC continuation (2026-10-20, inline pointer source locations)

- [ ] Register-only or optimized-away sources, virtual-base/member-pointer
      adjustments, nonconstant offsets, unbounded/mixed-type pointer
      arithmetic chains, nested VLA and pointer-to-pointer/indirect dynamic
      subobject paths,
      compound pointer expressions, mutable-parameter tracking, and optimized
      register/piece tracking remain open; this does not implement general
      variable-location tracking.

## RCC continuation (2026-10-20, inline symbolic pointer constants)

- [ ] General pointer arithmetic outside the bounded automatic-frame cases,
      nested paths beyond the tested fixed-size automatic two-dimensional
      arrays, pointer casts requiring target adjustment, VLA/pointer-based
      dynamic subobjects, mutable-parameter tracking, and general
      register/piece location tracking remain open.

## RIN/RLL/DRV fini-array format matrix (2026-10-20)

- [ ] Hardware loader execution of finalizers remains outside host validation.

## RCC continuation (2026-10-20, bounded inline pointer arithmetic in DWARF)

- [ ] Signed results too narrow to represent a masked unsigned range; other
      non-value-preserving conversion sequences;
      mixed-width subexpressions that cannot be safely flattened;
      non-frame-backed operands; constants wider than the target address;
      multiplication beyond same-width unsigned or signed compile-time
      coefficients, and other unhandled index operators; pointer
      chains with more than thirty-two dynamic terms;
      virtual-base/member-
      pointer adjustments, negative displacements not rooted at a statically
      indexed element, nested/VLA/pointer-based dynamic subobject paths,
      non-frame-backed indexes, and optimized register/piece location tracking
      remain open.

## RCC continuation (2026-10-20, typed-SSA reference temporary unwind)


## RCC continuation (2026-10-20, conditional local reference temporaries)

- [ ] Other conditional arm forms beyond the verified same-type call-argument
      prvalue and the bounded returned-prvalue form above, converted reference
      bindings, static/TLS lifetime, and other full-expression cleanup remain
      open.

## RCC continuation (2026-10-20, automatic temporary subobject references)

- [ ] Converted references, static/TLS local lifetime extension, additional
      conditional/subobject expression forms, and remaining full-expression
      cleanup paths remain open.

## RCC continuation (2026-10-20, converted local reference temporaries)

- [ ] Additional conditional/projection combinations, broader static/TLS
      lifetime extension, and remaining full-expression cleanup paths remain
      open.

## RCC continuation (2026-10-20, converted-result base-reference lifetime)


## RCC continuation (2026-10-20, constexpr inline integer parameter values)

- [ ] General optimized register/piece tracking and dynamic expressions or
      location ranges outside these explicitly bounded frame-backed forms
      remain open. See the current DWARF continuation in section 4 for the
      detailed residual scope.

## RCC continuation (2026-10-20, member-pointer qualification subsequence)

- [ ] General standard-conversion subsequences, other member-pointer ranks,
      reference bindings, and user-defined conversion ties remain open.

## RCC continuation (2026-10-20, nested data-member pointer qualification)

- [ ] Other nested member types, member-pointer owner adjustments, and general
      C++20 conversion-sequence ordering remain open.

## RCC continuation (2026-10-20, array-to-pointer qualification ranking)

- [ ] General standard-conversion subsequences, reference bindings, other
      pointer-to-member ranks, and user-defined conversion ties remain open.

## RCC continuation (2026-10-20, standard pointer conversion references)

- [ ] Other standard-conversion subsequences, reference-binding categories,
      pointer-to-member ranks, and user-defined conversion ties remain open.

## RCC continuation (2026-10-20, nested typed-SSA VLA aggregate copies)

- [ ] Broader VLA aggregate initialization/copy semantics, typed-SSA atomic
      operations/types beyond the scalar and fixed-size-pointer fetch-add
      subset, C++ class lifetime, and cleanup/unwind/control-flow interactions
      remain open.

## RCC continuation (2026-10-20, seq_cst atomic integer VLA access)

- [ ] Remaining aggregate sizes/layouts and non-trivial C++ objects, floating
      RMW, and complete C++ atomic API/concurrency semantics remain open.
      Scalar and bounded aggregate generic load/store/exchange/compare-exchange
      plus floating load/store/exchange/compare-exchange have dedicated tests.

## RCC continuation (2026-10-21, pointer-to-VLA increment strides)

- [ ] Additional VLA pointer forms beyond the covered offsets/subtraction,
      aggregate generic atomic builtins and operations, floating-point RMW,
      and complete C++ atomic operations remain open. Scalar generic/floating
      load/store/exchange/compare-exchange, integer RMW, test-and-set/clear,
      and fences have dedicated coverage.

## RCC continuation (2026-10-21, VLA pointer offsets)

- [ ] Remaining aggregate sizes/layouts, floating-point RMW, and complete
      C++ atomic operations remain open. Scalar generic and floating
      load/store/exchange/compare-exchange plus integral bitwise, min/max, and
      wraparound RMW are implemented and tested.

## RCC continuation (2026-10-21, typed-SSA pointer-to-VLA extents)

- [ ] Typed-SSA lowering for other explicit-order atomic builtins and RMW
      operators beyond integer fetch arithmetic and scalar exchange,
      floating/aggregate atomics, and general C++ atomics remains open.

## RCC continuation (2026-10-21, typed-SSA VLA pointer parameters)

- [ ] Typed-SSA lowering for other explicit-order atomic builtins and RMW
      operators beyond integer fetch arithmetic and scalar exchange,
      floating/aggregate atomics, and general C++ atomics remains open.

## RCC continuation (2026-10-21, typed-SSA integer atomic RMW)

- [ ] Other atomic integer RMW builtins,
      generic/aggregate atomic builtin forms, floating/aggregate atomics, and
      general C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA atomic load/store builtins)

- [ ] Other atomic integer RMW builtins,
      generic/aggregate builtin forms, floating/aggregate atomics, and general
      C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA atomic pointer fetch arithmetic)

- [ ] Other atomic integer RMW operators, generic/aggregate builtin forms,
      floating/aggregate atomics, and general C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA compare-exchange)

- [ ] Other atomic integer RMW operators, generic/aggregate builtin forms,
      floating/aggregate atomics, and general C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA bitwise atomic RMW)

- [ ] Generic/aggregate builtin forms, floating/aggregate atomics, and general
      C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA atomic test-and-set/clear)

- [ ] Other atomic integer RMW operators, generic/aggregate builtin forms,
      floating/aggregate atomics, and general C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA atomic fences)

- [ ] Other atomic integer RMW operators, generic/aggregate builtin forms,
      floating/aggregate atomics, and general C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA NAND/min/max atomic RMW)

- [ ] Generic/aggregate builtin forms, floating/aggregate atomics, and general
      C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA unsigned-wrap and sync bitwise RMW)

- [ ] Generic/aggregate builtin forms, floating/aggregate atomics, and general
      C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA legacy sync arithmetic RMW)

- [ ] Generic/aggregate builtin forms, floating/aggregate atomics, and general
      C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA legacy sync lock exchange)

- [ ] Generic/aggregate builtin forms, floating/aggregate atomics, general
      C++ atomic operations, and legacy sync compare-exchange builtins remain
      open.

## RCC continuation (2026-10-21, typed-SSA legacy sync compare-exchange)

- [ ] Generic/aggregate builtin forms, floating/aggregate atomics, and general
      C++ atomic operations remain open.

## RCC continuation (2026-10-21, typed-SSA generic floating atomics)

- [ ] Floating support remains limited to generic builtins and lock-free
      32-bit `float` on both targets / 64-bit `double` on AMD64. Standard
      `stdatomic.h` floating typedef/API coverage, aggregate and wider floating
      objects, and general C++ atomic conformance remain open.

## RCC continuation (2026-10-21, C++ scalar/pointer `std::atomic` and `atomic_flag`)

- [ ] Full `<atomic>` conformance remains open: type constraints/traits,
      complete constructor/API overload sets, and C++20 wait/notify operations.

## RCC continuation (2026-10-23, C++20 atomic bitwise compound assignment)

- [ ] C++ atomic type constraints/traits, remaining API overloads, and
      C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, C++ atomic non-member operations)

- [ ] C++ atomic type constraints/traits, remaining API overloads, and C++20
      wait/notify operations remain open.

## RCC continuation (2026-10-23, legacy atomic initialization compatibility)


## RCC continuation (2026-10-22, C++20 i686 `std::atomic<double>`)

- [ ] C++20 `<atomic>` constraints/type traits, complete constructor/API
      overload sets, and wait/notify operations remain open.

## RCC continuation (2026-10-22, inherited C++ static data members)

- [ ] The remaining `<atomic>` API conformance work remains open.

## RCC continuation (2026-10-21, C++ `static_cast` conversion functions)

- [ ] Full C++ explicit-cast coverage remains open for pointer-to-member
      adjustment edge cases and less-common standard conversion sequences.

## RCC continuation (2026-10-21, C++ class-target `static_cast`)

- [ ] Remaining class-target cast coverage includes other aggregate
      parenthesized-initialization edge cases, other class-prvalue uses outside
      same-type local/static-storage initialization, and overloaded conversion
      functions with non-exact result sequences.

## RCC continuation (2026-10-21, class-returning `operator->` proxies)


## RCC continuation (2026-10-21, parenthesized aggregate reference temporaries)

- [ ] Additional non-trivially-copyable aggregate contexts, thread-local
      initialization, and other class-prvalue contexts remain open.

## RCC continuation (2026-10-21, conversion-function member-pointer adjustment)

- [ ] Other pointer-to-member adjustment edge cases and standard conversion
      sequence ordering beyond promotion-versus-conversion and
      exact-versus-qualification remain open.

## RCC continuation (2026-10-21, conversion-function member-pointer owner ranking)

- [ ] Other member-type qualification/noexcept combinations,
      virtual/ambiguous owner paths, and broader standard conversion-sequence
      ordering remain open.

## RCC continuation (2026-10-21, dynamic nested automatic-array DWARF)

- [ ] VLA and pointer-to-pointer/indirect nested subobjects, target-adjusting
      casts, dynamic pointer arithmetic beyond the separately covered bounded
      forms, mutable parameter tracking, and optimized register/piece locations
      remain open.

## RCC continuation (2026-10-21, i686 unsigned 64-bit inline addition DWARF)

- [ ] General i686 unsigned 64-bit arithmetic, nonconstant operands, and other
      optimized multi-piece locations remain open.
  - [x] Verify a nonconstant global expression `left + right * 2ULL` passed to
        an inline unsigned 64-bit parameter. Evaluate i686 carry/wrap boundary
        patterns and check AMD64 global relocations plus the emitted shift
        operation in legacy and verified objects. `make
        test-debug-info-inline-expression` passes.

## RCC continuation (2026-10-22, i686 unsigned 64-bit inline bitwise DWARF)

- [ ] TLS or volatile/reference/atomic operands, wider computed i686 64-bit
      division/remainder expressions, and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-27, pointer arguments in dependent constexpr calls)

- [ ] Member-function-pointer owner/signature conversions, virtual constexpr
      dispatch outside a unique nonvirtual owner path, data-member-pointer
      owner-conversion paths beyond four inheritance steps, cv conversions
      from const-qualified source member pointers, and broader pointer
      conversions remain open.

## RCC continuation (2026-10-27, constexpr data-member-pointer owner conversion)

- [ ] Owner-conversion paths beyond four inheritance steps, further cv
      combinations from qualified source member pointers, and broader pointer
      conversions remain open.

## RCC continuation (2026-10-27, bounded constexpr member-function-pointer values)

- [ ] Other member-function-pointer signature/cv conversions and virtual
      constexpr dispatch beyond the tested global-object/unique-nonvirtual-base
      cases remain open.

## RCC continuation (2026-10-27, inherited member-function-pointer static adjustment)

- [ ] Runtime/dynamic virtual constexpr dispatch, virtual-base owner paths,
      secondary-base constexpr object-state access, and further
      member-function-pointer owner/signature conversions remain open.

## RCC continuation (2026-10-27, virtual member-function-pointer static initialization)

- [ ] Virtual constexpr dispatch beyond the tested global-object/unique-
      nonvirtual-base case and further member-function-pointer owner/signature
      conversions remain open.

## RCC continuation (2026-10-27, bounded constexpr virtual member-function-pointer dispatch)

- [ ] Extend constexpr virtual dispatch to runtime/dynamic object flows,
      virtual-base owner paths, and additional ambiguous or repeated-base
      cases. Broader constructor evaluation (non-empty constexpr constructor
      bodies, omitted/default-initialized subobjects, and other parameter
      forms such as references) and member-function-pointer owner/signature
      conversions remain open.

## RCC continuation (2026-10-27, secondary-base constexpr constructor state)

- [ ] Constructor bodies outside the recognized straight-line assignments,
      omitted nested subobject state when a body is present, mutable references
      to non-trivial union alternatives or untested lifetime transitions,
      other pointer-reference forms not covered by the scalar- and
      aggregate-returning evaluators, indeterminate-state analysis for other
      subobject forms, and complete virtual-base constructor evaluation remain
      open.

## RCC continuation (2026-10-22, i686 signed 64-bit variable inline DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 signed 64-bit constant bitwise DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 signed 64-bit constant inline DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 signed 64-bit unary inline DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 signed 64-bit constant multiplication DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 unsigned 64-bit constant shift DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 signed 64-bit constant shift DWARF)

- [ ] Broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 64-bit variable shift DWARF)

- [ ] Other count types/locations and broader optimized multi-piece locations
      remain open.

## RCC continuation (2026-10-22, i686 64-bit wide shift-count DWARF)

- [ ] Other non-frame-backed count forms/conversions, nonconstant i686 64-bit
      division/remainder, and broader optimized multi-piece locations remain
      open.

## RCC continuation (2026-10-22, dynamic inline floating parameters)

- [ ] Dynamic floating expressions/conversions beyond same-type
      frame-backed identifiers, `long double`, register-only locations, and
      general optimized inline-variable tracking remain open.

## RCC continuation (2026-10-22, i686 unsigned 64-bit constant divmod DWARF)

- [ ] Variable divisors, signed 64-bit division/remainder, non-frame-backed
      operands, and broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 computed inline shift counts)

- [ ] Non-frame-backed count operands, 64-bit count expressions outside the
      low-word-preserving subset above, variable i686 64-bit
      division/remainder, and broader optimized multi-piece locations remain
      open.

## RCC continuation (2026-10-22, i686 wide shift-count power-of-two remainder)

- [ ] General 64-bit computed count division/remainder, non-frame-backed
      operands, and broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, i686 signed wide shift-count remainder)

- [ ] General computed 64-bit count division/remainder, non-frame-backed
      operands, and broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-22, computed signed wide shift-count remainder)

- [ ] General computed 64-bit count division/remainder, non-frame-backed
      operands, and broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-23, i686 unsigned 64-bit constant divmod DWARF)

- [ ] TLS or volatile/reference/atomic operands, wider computed i686 64-bit
      division/remainder expressions, and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-23, i686 unsigned 64-bit divmod through UINT32_MAX)

- [ ] TLS or volatile/reference/atomic operands, wider computed i686 64-bit
      division/remainder expressions, and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-23, Windows MinGW structural NTTP host ABI)


## RCC continuation (2026-10-23, dependent class-template cv substitution)

- [ ] Full `<atomic>` type constraints/traits, remaining constructor/API
      overloads, and C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, C++20 atomic typedef aliases)

- [ ] Atomic type constraints/traits, remaining constructor/API overloads,
      and C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, C++ atomic non-member RMW API)

- [ ] Atomic type constraints/traits, remaining constructor/API overloads,
      and C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, C++20 atomic_flag test free functions)

- [ ] Atomic type constraints/traits, remaining constructor/API overloads,
      and C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, C++20 scalar `atomic_ref` operations)

- [ ] Remaining type/API constraints, broader `<atomic>` constructor/API
      coverage, and C++20 wait/notify operations remain open. Dependent
      evaluation is available for the implemented boolean type-trait builtins;
      traits not yet implemented by RCC and broader member-constraint/SFINAE
      cases remain open.

## RCC continuation (2026-10-23, in-class trailing requires clauses)


## RCC continuation (2026-10-23, const atomic type constraint)

- [ ] Other copy/move construction and assignment constraints, complete
      type-trait support, and C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, invalid atomic object types)

- [ ] General copy/move constructibility and assignability constraints,
      complete type-trait support, and C++20 wait/notify operations remain open.

## RCC continuation (2026-10-23, atomic deleted special-member constraints)

- [ ] Complete subobject constructibility/assignability beyond these explicit
      deleted-copy cases, including access control, overload viability, and all
      implicit special-member deletion interactions. Complete type-trait
      support and C++20 `atomic::wait`/`notify` also remain open.

## RCC continuation (2026-10-23, generic `std::atomic<T>` aggregate operations)


- [ ] Remaining aggregate/union default-member-initializer corners, widths
      above eight bytes, broader implicit special-member viability, complete
      type traits, and C++20 wait/notify remain open. Union atomic operations
      remain limited to the validated trivial-copyable subset.

## RCC continuation (2026-10-23, builtin feature queries)

- [ ] Inherited constructor-template resolution and remaining constrained
      constructor interactions remain open. Direct constructor templates and
      ordinary inherited constructors, including access/deletion in best-match
      selection, are covered below; implicit copy/move special-member viability,
      assignment traits, nothrow-constructibility, and remaining
      target-specific builtin-query cases also remain open.
      Continue instantiating real traits and comparing with GCC rather than
      treating header parsing as complete support.

## RCC continuation (2026-10-23, C++ `__is_trivial` builtin)

- [ ] Constrained and out-of-class-defaulted special-member eligibility and
      broader constructibility/assignability traits remain open; the
      `libcxx/type_traits.h` direct-compilation blocker is not resolved by this
      builtin alone.

## RCC continuation (2026-10-23, C++ `__is_standard_layout` builtin)

- [ ] Remaining broader C++ type-trait semantics remain open. Direct inclusion
      of the complete `libcxx/type_traits.h` is covered by the checked
      `test-cxx-libcxx-type-traits-direct` item below.

## RCC continuation (2026-10-23, C++ `__is_pod` builtin)

- [ ] Broader constructibility/assignability trait semantics remain open;
      complete-header direct compilation is covered by the checked fixture.

## RCC continuation (2026-10-23, GNU `__has_trivial_destructor` builtin)

- [ ] Remaining GNU special-member and C++ constructibility/assignability
      intrinsics remain open; complete-header direct compilation is covered by
      the checked fixture.

## RCC continuation (2026-10-23, C++ `__is_trivially_constructible` builtin)

- [ ] Full overload resolution for constructor templates, inherited and
      constrained constructors, complete implicit/out-of-class-defaulted
      special-member rules, and broad instantiation of `libcxx/type_traits.h`
      remain open. The former direct-probe blocker in dependent function-
      template call substitution for `decltype`/SFINAE (`is_convertible` and
      `is_nothrow_convertible`) is implemented and covered by the dedicated
      direct-header fixture. Continue the broader work from the first
      diagnostic in an instantiated trait; full-header direct compilation is
      separately checked above.

## RCC continuation (2026-10-23, global allocation operator declarations)

- [ ] Enforce all standard allocation-function signature restrictions and
      resolve user-defined allocation/deallocation overloads from `new` and
      `delete` expressions, including class-specific forms.
  - [x] Validate global `operator new`/`new[]` return type, target `std::size_t`
        first parameter, absence of a default on that parameter, and global
        namespace/non-static placement. Validate global `operator delete`/
        `delete[]` return and first-parameter types. The focused target rejects
        each invalid declaration on i686 and AMD64, accepts the valid overload
        set, and agrees with GCC C++20 diagnostics.
  - [x] Resolve scalar global `operator new` and `operator delete` from
        `new`/`delete` expressions alongside the implicit RinOS allocator
        candidate. Carry the selected deallocator through scalar destruction
        and exception cleanup. The regression executes replacement operators
        with both native code generation paths and checks the verified backend
        for i686/AMD64 at `-O0` and `-O2`; specialized array forms remain open.
  - [x] Resolve global `operator new[]`/`operator delete[]` for uninitialized
        arrays of scalar elements without cookies. Exercise replacement
        operators and the implicit RinOS fallback on i686 and AMD64, run the
        native x64 output, and verify both targets at `-O0`/`-O2` with no
        verified-backend fallback.
  - [x] Resolve global `operator new[]`/`operator delete[]` for explicitly
        initialized scalar arrays without placement arguments. Verify the
        requested byte extent, explicit values, zero-initialized omitted
        elements, GCC C++20, legacy i686/AMD64 generation and AMD64 execution,
        and verified i686/AMD64 `-O0`/`-O2` with zero fallback in
        `test-cxx-global-allocation-operators`.
  - [x] Resolve direct class-specific scalar `operator new`/`operator delete`
        before global replacements or the implicit RinOS allocator. Treat
        class-scope allocation functions as implicitly static, validate their
        signatures, and cover out-of-class definitions plus global-fallback
        suppression. `test-cxx-global-allocation-operators` passes GCC C++20,
        legacy i686/AMD64 generation and x64 execution, and verified backend
        i686/AMD64 at `-O0`/`-O2` with zero fallback.
  - [x] Extend class-specific overload resolution to uninitialized arrays of
        trivial class elements with no cookie or element initialization. Check
        the passed byte extent, selected `operator new[]`/`operator delete[]`,
        GCC C++20, legacy i686/AMD64 generation and x64 execution, and verified
        i686/AMD64 at `-O0`/`-O2` with zero fallback. The same fixture confirms
        that a class without member allocation operators uses the implicit
        RinOS allocator pair. Constructor/destructor arrays with cookies are
        covered by the follow-up below; placement arguments and constructor-
        failure matching placement delete remain open.
  - [x] Resolve public class-specific scalar and array allocation/deallocation
        operators inherited by an unambiguous derived class. Preserve triviality
        when a base is trivial and propagate nontrivial base lifetime state;
        verify derived byte extents and selected operators at runtime. GCC C++20
        and legacy i686/AMD64 generation plus x64 execution pass; verified
        i686/AMD64 `-O0`/`-O2` emits 11 functions with zero fallback. Conflicting
        direct-base scalar/array lookup is diagnosed as ambiguous; a public
        using-declaration selecting one direct base resolves both forms and is
        runtime-checked. RCC i686/AMD64 diagnostics and execution agree with GCC
        C++20. Multiple using-declarations retain same-signature candidates and
        diagnose overload ambiguity, matching GCC. Distinct placement overloads
        are exercised in the placement-allocation coverage below.
        Repeated and virtual diamond allocation lookup passes GCC and both RCC
        target generations. Virtual-base object lifetime lowering and bases
        requiring constructor/destructor lowering remain open. Private
        using-declarations reject external allocation.
  - [x] Parse placement allocation arguments and pass them into global and
        class-specific scalar and plain trivial-array operator new lookup.
        Verify exact scalar/array byte extents, overload selection from two
        public base using-declarations, global placement operators, x64
        execution, GCC C++20, and verified i686/AMD64 -O0/-O2 with zero
        fallback. A placement call with no matching operator is diagnosed
        instead of silently using the RinOS allocator.
  - [x] Distinguish parenthesized type-id new forms such as new (int)(value)
        from placement argument lists; verify GCC C++20, x64 execution, and
        verified i686/AMD64 -O0/-O2 with zero fallback.
  - [x] Add an allocator-free Windows entry harness for allocation fixtures
        that define strong `rin_malloc`/`rin_free` hooks, while retaining the
        generic harness's allocator defaults for other tests. The complete
        `test-cxx-global-allocation-operators` target passes.
  - [x] Resolve ordinary one-argument global and class-specific
        `operator new[]`/`operator delete[]` for cookie-bearing class arrays
        with `noexcept` default constructors and destructors. Pass the
        cookie-inclusive byte extent to allocation and the original allocation
        address to deallocation in legacy codegen and typed SSA. Verify i686/
        AMD64 generation, AMD64 runtime behavior, and verified backend output
        with zero fallback for both targets at `-O0` and `-O2` in
        `test-cxx-global-allocation-operators`.
  - [x] Pass one pointer placement argument to a class-specific
        `operator new[]` for a cookie-bearing array with `noexcept` default
        construction/destruction. Verify the pointer and cookie-inclusive size,
        normal `delete[]`, i686/AMD64 generation, AMD64 runtime, and verified
        backend output with zero fallback for both targets at `-O0` and `-O2`
        in `test-cxx-global-allocation-operators`.
  - [x] Pass multiple pointer placement arguments to a class-specific
        `operator new[]` for cookie-bearing arrays with `noexcept` default
        construction/destruction. Verify two arguments and six arguments (the
        sixth passed on the AMD64 stack), their values and cookie-inclusive
        size, normal `delete[]`, i686/AMD64 generation, AMD64 runtime, and
        verified output with zero fallback for both targets at `-O0` and `-O2`
        in `test-cxx-global-allocation-operators`.
  - [x] Resolve global `operator new[]`/`operator delete[]` for cookie-bearing
        class arrays with explicit per-element constructor arguments. Verify
        constructor values, destructor count, cookie-inclusive allocation size,
        GCC C++20, legacy i686/AMD64 generation and AMD64 execution, plus
        verified i686/AMD64 output at `-O0`/`-O2` with zero fallback in
        `test-cxx-global-allocation-operators`.
  - [x] Resolve class-specific `operator new[]`/`operator delete[]` for cookie-
        bearing class arrays with explicit per-element constructor arguments.
        Verify constructor values, destructor count, cookie-inclusive size,
        strict GCC C++20, legacy i686/AMD64 generation and AMD64 execution, and
        verified i686/AMD64 output at `-O0`/`-O2` with zero fallback in
        `test-cxx-global-allocation-operators`.
  - [x] For cookie-bearing class arrays with class-specific placement
        allocation taking pointer/integer arguments, preserve the evaluated
        values through constructor failure, destroy completed elements in
        reverse order, then invoke the matching placement `operator delete[]`.
        Cover both explicit per-element initializers and default construction;
        the runtime checks the cookie-inclusive extent, both delete arguments,
        destructor order, i686/AMD64 legacy generation and AMD64 execution,
        plus verified i686/AMD64 `-O0`/`-O2` with zero fallback and x64 runtime
        execution in `test-cxx-global-allocation-operators`.
  - [x] Pass scalar `float`/`double` placement arguments through the AMD64 SSE
        argument registers and stack overflow area, independently of integer registers.
        The constructor-failure cleanup thunk restores the same argument mix;
        the regression also exhausts both register classes. Verify AMD64 legacy
        runtime, i686/AMD64 verified output at `-O0`/`-O2` with zero fallback,
        i686 legacy object generation, and strict GCC C++20 in
        `test-cxx-global-allocation-operators`.
  - [x] Lower i686 signed/unsigned 64-bit placement arguments as low/high
        32-bit ABI words in both the allocation call and matching constructor-
        failure cleanup thunk. The regression preserves `0x1122334455667788`
        among floating and integer register/stack arguments. The full
        `test-cxx-global-allocation-operators` gate passes with verified i686
        and AMD64 output at `-O0`/`-O2`, zero fallback, verified AMD64 runtime,
        and strict GCC C++20. The 32-bit verified runner executes the i686
        objects at `-O0` and `-O2` under WSL; legacy i686 execution also links
        and runs there with the existing i686 exception runtime. The legacy
        AMD64 runtime passes as well.
  - [x] Lower trivial aggregate-by-value placement arguments through i686 and
        AMD64 allocation calls and matching constructor-failure cleanup thunks.
        Cover a mixed SSE/INTEGER 16-byte aggregate and a 24-byte MEMORY-class
        aggregate; verify saved cleanup-record sizing, argument preservation,
        two completed-element destructors in reverse order, and matching
        placement delete arguments. `test-cxx-global-allocation-operators`
        passes legacy i686/AMD64 runtime and verified i686/AMD64 generation
        with zero fallback at `-O0`/`-O2`; WSL executes all four verified
        objects, and strict GCC C++20 syntax plus the Windows gate pass.
  - [x] Extend aggregate-by-value placement allocation and constructor-failure
        cleanup to aggregates with explicit 16-byte alignment. Preserve the
        aggregate's alignment in allocation temporaries and cleanup records.
        `test-cxx-global-allocation-operators` passes legacy i686/AMD64 runtime,
        verified i686/AMD64 output with zero fallback at `-O0`/`-O2`, verified
        i686 and AMD64 runtime (including explicit AMD64 `-O2` execution), and
        strict GCC C++20 syntax on Windows and POSIX hosts.
  - [x] Extend x86_64 aggregate return handling to explicitly 16-byte-aligned
        mixed SSE/INTEGER aggregates. Preserve both ABI return registers in the
        legacy caller and lower the return/caller through verified SSA.
        `test-cxx-global-allocation-operators` passes legacy i686/AMD64 runtime,
        verified i686/AMD64 `-O0`/`-O2` with zero fallback, verified AMD64
        `-O0`/`-O2` runtime, alignment/size static assertions, and strict GCC
        C++20 syntax on Windows and POSIX hosts.

## RCC continuation (2026-10-23, C++ declaration attributes in linkage blocks)

- [ ] Other class-template redeclaration and attribute-ordering cases remain
      open.

## RCC continuation (2026-10-23, GNU `__has_trivial_constructor` builtin)

- [ ] Remaining GNU special-member and C++ constructibility/assignability
      intrinsics remain open; complete-header direct compilation is covered by
      the checked fixture.

## RCC continuation (2026-10-30, GNU `__has_nothrow_constructor` builtin)

- [ ] Broader GNU special-member, constructibility, and assignability
      conformance remains open.

## RCC continuation (2026-10-23, class typedefs and function-type packs)


## RCC continuation (2026-10-24, class partial-specialization pack declarators)


## RCC continuation (2026-10-24, local declaration attributes)

- [ ] Other declaration/attribute ordering cases remain open; class-member
      behavior is covered by the same fixture.

## RCC continuation (2026-10-24, C++ constructibility trait)

- [ ] Remaining implicit copy/move deletion and access rules, more complex
      virtual-base inherited-constructor cases, and broader trait conformance
      remain open.

## RCC continuation (2026-10-24, assignability intrinsic)

- [ ] Constrained assignment-template edge cases, unusual cv/ref and union
      special-member rules, complete implicit copy/move access/deletion
      conformance, `is_nothrow_constructible`, and broader type-trait coverage
      remain open.
  - [x] Parse file-scope, namespace-scope, nested, and function-local C++ union
        definitions through the C++ class member parser. Model overlaid field
        layout and alignment, preserve union default-public access, support one
        default member initializer, and lower user-defined plus explicitly
        defaulted trivial copy assignment. Verify bytewise assignment when an
        unrelated `operator=(int)` overload is declared first, forward
        declarations, nested/local methods, GCC C++20 parity, i686/AMD64 object
        generation, and x64 host execution. Reject reference fields, virtual
        members, base classes, and multiple default member initializers on both
        targets.
  - [x] Parse namespace-qualified definitions for previously declared,
        named non-template class and union methods through one shared path.
        Reuse the in-class declaration for overload selection, access, mangling,
        and implicit-object ABI; cover static/private methods, inherited
        defaults, cv/ref qualifiers, `noexcept`, pointer/reference results, and
        overloads. GCC C++20 syntax and symbol names match, and i686/AMD64
        execution tests include assignment through returned references.
  - [x] Define previously declared non-template constructors outside their
        class, matching the declaration overload and preserving its default
        arguments while binding definition parameter names to constructor
        initialization. Cover namespace-qualified and namespace-relative
        owners, default/explicit/overloaded constructors, member initializer
        lists, constructor bodies, mismatched signatures, added defaults, and
        redefinitions. GCC C++20 syntax plus i686/AMD64 generation and runtime
        tests pass.
  - [x] Define namespace-qualified and namespace-relative non-template
        destructors outside their classes. Match the declared destructor,
        preserve its exception specification, register its body for ordinary
        method emission and recognized cleanup lowering, and verify automatic
        object lifetime execution plus mismatch/redefinition diagnostics on
        i686 and AMD64.
  - [x] Define and call a namespace-qualified non-template binary
        `operator+` outside its class using the existing member declaration for
        overload lookup, return type, mangling, and implicit-object ABI. Verify
        result execution plus return-type mismatch and redefinition diagnostics
        for i686 and AMD64.
  - [x] Define a namespace-qualified non-template `operator bool() const
        noexcept` outside its class. Reuse the declared conversion target and
        member ABI, perform the implicit conversion at a call site, and verify
        exception-specification, target mismatch, and redefinition diagnostics
        for i686 and AMD64.
  - [x] Define ref-qualified unary `operator*() &` and `operator*() &&`
        outside a named non-template class. Verify declaration matching,
        lvalue/rvalue-reference result categories, i686/AMD64 output, and AMD64
        execution; convert a class to a namespace-aliased function-pointer type
        through an out-of-class conversion function and execute the result.
        GCC C++20 `-Werror` execution agrees, and a definition with the wrong
        ref-qualifier is rejected for both targets.
  - [x] Normalize reference types to their referred-to class during binary
        operator lookup without replacing operand expressions, so ref-qualified
        member overload selection sees lvalue/xvalue category and a non-member
        overload is discovered when its right operand is an xvalue. Regressions
        cover `T& + int`, `T&& + int`, and `int + T&&`; GCC C++20 `-Werror`,
        i686/AMD64 generation, and AMD64 execution pass.
  - [x] Apply the same reference-aware lookup to C++20 relational rewriting
        through integer-returning `operator<=>`. A ref-qualified spaceship
        selects distinct lvalue/xvalue results for `T < int`; GCC C++20
        `-Werror`, i686/AMD64 generation, and AMD64 execution pass.
  - [x] Cover non-member integer-returning `operator<=>` lookup when the only
        class operand is an xvalue on the right (`int < T&&`). GCC C++20
        `-Werror`, i686/AMD64 generation, and AMD64 execution pass.
  - [ ] Extend out-of-class definitions to remaining overloaded operators and
        conversion-type-id declarators, member templates and explicit
        specializations, advanced nested/template owner qualification, and
        remaining ABI/lifetime coverage.
  - [x] Recognize the standard by-value copy-assignment form
        (`operator=(T)` and top-level-const `operator=(const T)`) as a copy
        special member. Keep it in ordinary assignment overload resolution,
        suppress the implicit copy/move assignment candidates it replaces, and
        require viable copy construction for the by-value argument. Direct
        libcxx assignability/trivial-copyability probes, an emitted rvalue
        assignment call, deleted-copy-constructor rejection, and rejection of
        an invalid defaulted by-value signature pass against GCC C++20 for
        i686 and AMD64.

## RCC continuation (2026-10-24, inherited constructor-template base order)

- [ ] Additional virtual-base constructor chains, broader constructor
      lifetime/exception cleanup, remaining
      implicit copy/move access/deletion rules, additional
      `is_nothrow_constructible` edge cases, and broader type-trait coverage
      remain open.

## RCC continuation (2026-10-24, inherited constructor-template traits)

- [ ] More complex virtual-base cases, remaining implicit copy/move
      deletion/access rules, and broader type-trait conformance remain open.

## RCC continuation (2026-10-24, no-throw constructibility)

- [ ] Complete implicit copy/move deletion/access rules beyond this tested
      matrix and broader type-trait conformance.

## RCC continuation (2026-10-25, template-kind union access)


## RCC continuation (2026-10-25, reference sizeof and alignof)


## RCC continuation (2026-10-25, C23 nullptr)


## RCC continuation (2026-10-25, cv-qualified constrained assignment)

- [ ] Other constrained assignment-template cv/ref cases, union special
      members, and complete copy/move deletion/access conformance remain open.

## RCC continuation (2026-10-25, C23 static_assert keyword)

- [ ] Broader C23 language and library conformance remains open.

## RCC continuation (2026-10-25, out-of-class class-template members)

- [ ] Explicit member specializations through dependent owner chains, remaining
      overloaded operator forms, and other ABI/lifetime cases remain open.

## RCC continuation (2026-10-25, member-template lookahead and glvalue category)

- [ ] Explicit member specializations through dependent owner chains, other
      overloaded operator forms, and remaining ABI/lifetime cases remain open.

## RCC continuation (2026-10-25, class-template-owner member-template specialization)

- [ ] Additional partially dependent owner patterns, other overloaded
      operator forms beyond those covered above, and remaining ABI/lifetime
      cases remain open.

## RCC continuation (2026-10-25, dependent out-of-class conversion target)


## RCC continuation (2026-10-25, logical-not inline integer DWARF)

- [ ] Other unsupported runtime expression trees, mutable inline-parameter
      locations, register-only sources, and general optimized inline-variable
      tracking remain open.

## RCC continuation (2026-10-25, i686 wide logical-not inline DWARF)

- [ ] Other non-frame-backed 64-bit expression sources and broader optimized
      multi-piece variable locations remain open.

## RCC continuation (2026-10-25, inline logical-not of integer equality DWARF)

- [ ] Mixed-type conversions, i686 wide comparisons, and other unsupported
      runtime expression trees remain open.

## RCC continuation (2026-10-25, inline integer comparison DWARF)

- [ ] Mixed-rank conversions beyond the tested `int`/`unsigned int` pair,
      i686 comparisons wider than its DWARF stack, and other unsupported
      runtime expression trees remain open.

## RCC continuation (2026-10-25, integer casts in inline DWARF expressions)

- [ ] Other implicit conversions outside this integer-comparison path, casts
      involving i686-wide operands, and unsupported expression trees remain
      open.

## RCC continuation (2026-10-25, implicit integer comparison conversions)

- [ ] Target-dependent `long` and 64-bit scoped-enum underlying types,
      narrowing/mixed-rank enum conversions, larger computed expression trees
      beyond bounded logical/conditional and
      multiplication cases, additional computed non-frame-backed i686 wide
      operands beyond global bool/8/16/32-bit widening and the completed global
      unary,
      bitwise, comparison, add/subtract, multiply, shift, and 32-bit-literal
      divide/remainder forms, other AMD64 computed-global
      multiplication shapes and divide/remainder, additional shift-count
      widths/conversions and shift forms, and mixed-rank conversion matrices
      remain open.

## RCC continuation (2026-10-26, signed i686 global 64-bit addition/subtraction)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-26, signed i686 global 64-bit bitwise operations)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-26, signed i686 global 64-bit multiplication)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-26, signed i686 64-bit division and remainder)

- [ ] Wider computed signed operand trees beyond identifier operands, unary
      +/- and same-type signed 64-bit casts; TLS or
      volatile/reference/atomic operands; and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-26, signed i686 runtime divmod unary operands)

- [ ] Broader computed signed operand trees, width-changing casts,
      TLS or volatile/reference/atomic operands, and optimized
      multi-piece locations remain open.

## RCC continuation (2026-10-27, nested multiple-pointer structural NTTP)

- [ ] Other standard-valid structural class NTTP member shapes and broader
      mangling substitution contexts remain open.

## RCC continuation (2026-10-27, batched structural NTTP symbol checks)


## RCC continuation (2026-10-27, i686 static-local signed divmod DWARF)

- [ ] Volatile/reference/atomic operands, wider computed signed expression
      trees, width-changing casts, and broader
      optimized multi-piece locations remain open.

## RCC continuation (2026-10-27, i686 unsigned static-local divmod DWARF)

- [ ] Volatile/reference/atomic operands, wider computed i686 64-bit
      division/remainder expressions, and broader
      optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, constexpr constructor local references)


## RCC continuation (2026-10-28, mutable constexpr constructor references)


## RCC continuation (2026-10-28, constexpr reference initializes local)


## RCC continuation (2026-10-28, signed i686 TLS divmod DWARF)

- [ ] Volatile/reference/atomic operands, wider computed signed expression
      trees, and broader optimized
      multi-piece locations remain open.

## RCC continuation (2026-10-28, unsigned i686 TLS divmod DWARF)

- [ ] Volatile/reference/atomic operands, wider computed i686 64-bit
      division/remainder expressions, and broader
      optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, i686 function-local TLS divmod DWARF)

- [ ] Volatile/reference/atomic operands, wider computed i686 64-bit
      division/remainder expressions, and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, signed i686 TLS add/sub DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, signed i686 TLS bitwise DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, signed i686 TLS multiplication DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, unsigned i686 TLS comparison DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, signed i686 TLS comparison DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, function-local static TLS comparisons)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, function-local static TLS arithmetic)


## RCC continuation (2026-10-28, function-local non-TLS static arithmetic)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, function-local non-TLS static comparisons)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, function-local static unary negation DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, function-local static bitwise complement DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, signed static logical-not DWARF)

- [ ] Volatile/reference/atomic operands and broader optimized multi-piece
      locations remain open.

## RCC continuation (2026-10-28, unsigned i686 static-local dynamic-shift DWARF)

- [ ] Atomic operands, wider computed signed trees, and
      broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, i686 TLS dynamic-shift DWARF)


## RCC continuation (2026-10-28, signed i686 static dynamic-shift DWARF)

- [ ] Atomic operands, wider computed signed trees, and
      broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, namespace-scope TLS dynamic-shift DWARF)

- [ ] Atomic operands, wider computed signed trees, and
      broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, volatile i686 dynamic-shift DWARF)


## RCC continuation (2026-10-28, volatile namespace-scope TLS shift DWARF)


## RCC continuation (2026-10-28, volatile block-scope static shift DWARF)


## RCC continuation (2026-10-28, volatile block-scope static TLS shift DWARF)


## RCC continuation (2026-10-28, signed volatile i686 dynamic-shift DWARF)

- [ ] Atomic operands, deeper reference chains/indirect sources, wider computed
      signed trees, and broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, volatile lvalue-reference inline DWARF)

- [ ] Atomic operands, reference chains beyond one lvalue alias indirection,
      i686 computed
      signed trees, and broader optimized multi-piece locations remain open.

## RCC continuation (2026-10-28, signed x64 computed-global DWARF)


## RCC continuation (2026-10-28, signed x64 TLS computed DWARF)


## RCC continuation (2026-10-28, signed volatile x64 global shift DWARF)


## RCC continuation (2026-10-28, signed volatile x64 TLS shift DWARF)


## RCC continuation (2026-10-28, volatile signed x64 left-shift DWARF)


## RCC continuation (2026-10-28, frame-indirect scalar parameter DWARF)


## RCC continuation (2026-10-28, SDK inline assembly and C null constants)


## RCC continuation (2026-10-28, compute local-size shader builtins)


## RCC continuation (2026-10-28, nested frame-backed signed i686 DWARF)

- [ ] Atomic operands beyond the bounded global nested add/sub, divmod, and
      bitwise forms, volatile operands outside the bounded global/TLS and
      escaped automatic bitwise/divmod forms, more general computed
      division/remainder operands, and optimized multi-piece locations remain
      open.
  - [x] Extend bounded signed i686 inline parameter bitwise `&`, `|`, and `^`
        expressions to namespace-scope `_Atomic long long` operand pairs.
        Emit four global relocations and two 32-bit `DW_OP_piece` values per
        expression; interpret six high-bit and word-boundary operand pairs in
        legacy and verified C objects. `test-debug-info-inline-expression`
        and the full `test-debug-info` gate pass.
  - [x] Extend those signed i686 bitwise expressions to automatic
        `_Atomic long long` operand pairs. Resolve each frame offset, emit no
        global relocations, and verify the two frame-backed 32-bit pieces and
        all three operations in legacy and verified C objects. The focused and
        full DWARF gates pass.
  - [x] Extend i686 64-bit atomic bitwise DWARF to automatic signed/unsigned
        operand pairs in both orders. Resolve both frame offsets, emit no
        global relocations, and verify `&`/`|`/`^` in legacy and verified C
        objects. Focused and full DWARF gates pass.
  - [x] Extend signed i686 bitwise expressions to volatile namespace-scope
        `long long` pairs. Preserve four global relocations and verify each
        source's initialized value plus `&`/`|`/`^` results in legacy and
        verified C objects.
  - [x] Extend signed i686 bitwise expressions to namespace-scope
        `_Thread_local _Atomic long long` pairs. Emit `TLSOFF32S` relocations
        and `DW_OP_form_tls_address`, then verify both TLS template values and
        all three operations in legacy and verified C objects. Focused and
        full DWARF gates pass.
  - [x] Extend signed i686 bitwise expressions to volatile namespace-scope
        TLS `long long` pairs. Verify `TLSOFF32S` relocations,
        `DW_OP_form_tls_address`, initialized TLS values, and `&`/`|`/`^` in
        legacy and verified C objects.
  - [x] Extend signed i686 bitwise expressions to escaped automatic volatile
        `long long` pairs. Resolve both frame offsets, emit no global
        relocations, and verify frame-backed `&`/`|`/`^` values in legacy and
        verified C objects. Focused and full DWARF gates pass.
  - [x] Extend signed i686 variable division/remainder DWARF to escaped
        automatic volatile `long long` pairs. Resolve both frame offsets,
        emit no global relocations, and verify the signed boundary matrix for
        `/` and `%` in legacy and verified C objects. Focused and full DWARF
        gates pass.
  - [x] Extend i686 unsigned constant-divisor division/remainder DWARF for
        divisor 7 to escaped automatic volatile `unsigned long long` locals.
        Resolve the frame location, emit no global relocations, and verify the
        full-width input matrix for `/` and `%` in legacy and verified C
        objects. Focused and full DWARF gates pass.
  - [x] Extend signed i686 constant-divisor division/remainder DWARF for
        divisor -7 to escaped automatic volatile `long long` locals. Resolve
        the frame location, emit no global relocations, and verify signed
        boundary inputs for `/` and `%` in legacy and verified C objects.
        Focused `test-debug-info-inline-expression` and full
        `test-debug-info` gates pass.
  - [x] Extend signed i686 constant-divisor division/remainder DWARF for
        divisor -7 to escaped automatic `_Atomic long long` locals. Permit
        atomic-qualified frame storage in the value-type match, resolve the
        frame location, emit no global relocations, and verify signed boundary
        inputs for `/` and `%` in legacy and verified C objects. Focused
        `test-debug-info-inline-expression` and full `test-debug-info` gates
        pass.
  - [x] Extend unsigned i686 constant-divisor division/remainder DWARF for
        divisor 7 to escaped automatic `_Atomic unsigned long long` locals.
        Resolve the frame location, emit no global relocations, and verify the
        full-width input matrix for `/` and `%` in legacy and verified C
        objects. Focused `test-debug-info-inline-expression` and full
        `test-debug-info` gates pass.
  - [x] Extend unsigned i686 constant-divisor division/remainder DWARF for
        high divisor `0x8000000000000001` to escaped automatic
        `_Atomic unsigned long long` locals. Resolve the frame location, emit
        no global relocations, and verify full-width input boundaries in legacy
        and verified C objects. Focused `test-debug-info-inline-expression`
        and full `test-debug-info` gates pass.

## RCC continuation (2026-10-28, C++20 relational rewrite candidate ranking)

- [ ] Complete the full standard candidate set and ranking interactions,
      including remaining built-in conversion candidates, function-template
      ordering, and hidden-friend/ADL corner cases; retain the broader C++20
      overload conformance item as open.
  - [x] Add built-in equality and relational candidates for class conversion
        functions returning object pointers or unscoped enum types. Rank both
        operands through the same conversion-sequence comparison used by
        user-defined candidates, and reject conversion from one enum type to a
        different enum candidate. Strict GCC C++20 and RCC i686/AMD64 generation
        plus x64 execution pass; scoped-enum mismatch diagnostics produce no
        object on both targets through `test-cxx-spaceship`.

## RCC continuation (2026-10-28, hidden-friend ADL candidate identity)

- [ ] Continue auditing ADL candidate identity and hidden-friend lookup across
      function-template redeclarations, specializations, and the remaining
      C++20 candidate-set and overload-conformance cases.
- [ ] Audit fixed/defaulted parameters before packs and more complex explicit
      argument partitioning; preserve ambiguity and non-match behavior against
      GCC C++20.
  - [x] Verify candidate-specific explicit arguments with a fixed non-type
        parameter before a type pack, plus deduced/defaulted fixed type and
        non-type parameters before the pack. Check the GCC C++20 runtime oracle
        and RCC i686/AMD64 generation plus x64 execution through
        `test-cxx-function-template-overloads`; broader partitioning remains
        open.
  - [x] Evaluate `sizeof...(Pack)` in constexpr function-template calls using
        per-parameter pack counts, including empty/nonempty type and non-type
        packs, adjacent packs, and an overload with a trailing defaulted
        template parameter. Accept unnamed expanded function parameters while
        binding constexpr calls. GCC C++20 and the full
        `test-cxx-function-template-overloads` gate pass on i686/AMD64 with
        runtime execution.
  - [x] Clone and substitute function-template parameter default arguments
        with the active specialization's per-parameter pack counts, so
        `sizeof...(Pack)` is concrete before semantic analysis. Cover empty and
        nonempty type and non-type packs; strict GCC C++20 and the full
        `test-cxx-function-template-overloads` gate pass on both target widths
        with runtime execution.
  - [x] Preserve the separate ranges of an explicitly supplied type pack, an
        intervening defaulted non-type parameter, and a later deduced non-type
        pack. Expand folds from each pack's own range, give expanded function
        parameters distinct bindings, and preserve the empty comma-fold void
        identity. GCC C++20 and RCC agree on runtime results and exact Itanium
        symbols; i686/AMD64 generation, verified-backend emission with zero
        fallback, and no-match/no-object checks pass in the Windows overload
        regression target.
  - [x] Preserve an explicit fixed non-type argument before the explicit type
        pack while partitioning the later defaulted fixed non-type argument and
        deduced non-type pack. Verify nonempty and empty pack runtime cases,
        GCC/RCC Itanium symbol parity, i686/AMD64 verified-backend emission with
        zero fallback, and mismatch diagnostics with no object output through
        `test-cxx-function-template-overloads`.

## RCC continuation (2026-10-29, volatile i686 wide division DWARF)

- [ ] Extend computed division/remainder expressions to broader operand trees
      and atomic sources; cover additional optimized multi-piece expression
      shapes and widen atomic bitwise operands beyond the verified
      mixed-signedness pair.
  - [x] Add recursive i686 64-bit division/remainder DWARF expressions for
        signed and unsigned frame-backed operands built from supported integer
        expression trees. Verify computed `dividend + 17` and `divisor * 2 + 1`
        inputs over full-width boundary matrices in legacy and verified objects
        at `-O1` and `-O2`; `test-debug-info-inline-expression` passes. The new
        path excludes volatile, atomic, reference, static, global, and TLS
        leaves; their remaining coverage stays open below.
  - [x] Extend i686 unsigned 64-bit constant-divisor division/remainder DWARF
        values to address-backed atomic global sources. Verify divisor 7,
        full-width values, and source relocations in legacy and verified
        objects through `test-debug-info-inline-expression`.
  - [x] Extend i686 unsigned 64-bit variable-divisor division/remainder DWARF
        values to atomic global dividend and divisor operands. Verify both
        operations, both relocations, and the full operand matrix in legacy and
        verified objects through `test-debug-info-inline-expression`.
  - [x] Extend i686 signed 64-bit variable-divisor division/remainder DWARF
        values to atomic global dividend and divisor operands. Verify signed
        results, both relocations, and the full operand matrix in legacy and
        verified objects through `test-debug-info-inline-expression`.
  - [x] Extend i686 signed 64-bit constant-divisor division/remainder DWARF
        values to address-backed atomic global sources. Verify divisor 7,
        full-width signed results, source relocations, and expression values
        for both direct and unary-negated atomic dividends, in normal and
        verified objects with the complete inline-expression verifier.
  - [x] Extend i686 signed 64-bit variable-divisor division/remainder DWARF
        values to escaped automatic atomic operand pairs. Read each operand
        from its frame location, emit no global relocations, and verify both
        operations across the signed operand matrix in normal and verified
        objects with the complete inline-expression verifier.
  - [x] Extend i686 64-bit atomic global bitwise DWARF to usual arithmetic
        conversions between signed and unsigned `long long` operands, in both
        operand orders. Verify `&`, `|`, `^`, four relocations, and the full
        value matrix in legacy and verified objects through
        `test-debug-info-inline-expression`.

## RCC continuation (2026-11-04, optimized inline-variable DWARF)

- [ ] Additional computed division/remainder trees beyond the current C
      corpus, remaining i686 64-bit atomic store shapes, further atomic
      read-modify-write forms, and untested volatile/TLS/atomic operand
      combinations remain open. Covered signed reference and atomic cases, and
      unsigned reference parameters plus indirect reference initializers, are
      recorded in the checked items below.
  - [x] Add computed signed and unsigned i686 divmod trees over ordinary
        frame-backed parameters, with a full-width expression evaluator matrix
        in normal and verified `-O1`/`-O2` objects. Atomic stores/RMW and
        volatile/reference/TLS source leaves are outside this subtask.
  - [x] Extend those frame-backed expression trees to signed and unsigned
        constant-divisor division and remainder (`-7` and `7`). Check full-width
        boundary matrices against emitted DWARF in legacy and verified `-O1`/
        `-O2` objects with `test-debug-info-inline-expression`.
  - [x] Verify unsigned divmod over recursive bitwise frame-backed operands:
        `dividend ^ 0x8000000000000001` and `(divisor & 255) + 1`. The full-width
        matrix passes for division and remainder in legacy and verified
        `-O1`/`-O2` objects through `test-debug-info-inline-expression`.
  - [x] Verify signed and unsigned divmod over conditional frame-backed
        expression trees, including both branches of the dividend and divisor.
        The full-width matrix passes for division and remainder in legacy and
        verified `-O1`/`-O2` objects through
        `test-debug-info-inline-expression`.
  - [x] Verify unsigned divmod over nested conditional frame-backed expression
        trees in both dividend and divisor, including all four nested branch
        combinations. The full-width matrix passes for division and remainder
        in legacy and verified `-O1`/`-O2` objects through
        `test-debug-info-inline-expression`.
  - [x] Preserve unsigned i686 divmod values when the dividend is the result
        of assignment to a 64-bit atomic integer, with volatile and
        nonvolatile global and automatic-local targets, nonvolatile and
        volatile pointer-indirect targets, and volatile and nonvolatile TLS
        global targets.
        Use a parameter RHS for each; also cover a computed
        `parameter + 0x123456789abcdef0` RHS for a nonvolatile global target.
        Use divisor `2 * parameter + 1`. Restrict safe inline substitution to
        this supported integer width. Retain the one-parameter, one-use side
        effect exactly once. Describe each assignment value from its RHS frame
        expression. The dedicated fixture evaluates full-width division and
        remainder matrices in legacy `-O1`/`-O2` objects through
        `test-debug-info-inline-expression`. Its generated i686 assembly has
        six global store references, four TLS `@NTPOFF` references, and
        eighteen locked `cmpxchg8b` sequences, one per entry function, at both
        optimization levels. This covers volatile and nonvolatile TLS global
        assignment values. The existing verified corpus also emits with zero
        fallback. Verified i686 `-O1`/`-O2` objects emit all 19 fixture
        functions with zero fallback; the 18 atomic stores call the existing
        `__rin_atomic_store_v1` runtime, and the DWARF value matrix passes on
        those objects. Other atomic-store shapes and atomic RMW remain open.
  - [x] Verify unsigned divmod with a dynamic 64-bit left-shift dividend and
        computed nonzero divisor. Cover shift counts 0, 1, 2, 7, 31, 32, 33,
        and 63, including a zero raw factor, across the full-width matrix in
        legacy and verified `-O1`/`-O2` objects through
        `test-debug-info-inline-expression`.
  - [x] Verify unsigned i686 `/` and `%` DWARF values over a computed XOR
        dividend and dynamic divisor through reference parameters and
        references initialized by dereferencing pointer parameters. Exercise
        eight unsigned dividend patterns against seven nonzero divisor
        patterns for both operations in legacy and verified C++20 i686
        objects. `test-debug-info-inline-expression` and the full
        `test-debug-info` gate pass. Unsigned global/static reference aliases
        are covered by the 2026-11-07 continuations; unsigned TLS aliases and
        atomic stores/RMW remain open. Unsigned atomic-load
        operands and plain-volatile global/TLS/automatic-local leaves are
        covered by the following continuations.

## RCC continuation (2026-10-29, non-type packs in class partial specializations)


## RCC continuation (2026-10-29, member initializer scalar calls)


## RCC continuation (2026-10-29, nested member initializer calls)


## RCC continuation (2026-10-30, typed-SSA generic aggregate atomics)


## RCC continuation (2026-10-31, typed-SSA under-aligned aggregate atomics)

- [ ] Complete the standard-conforming `std::atomic<T>` operation surface and
      concurrency/memory-order coverage for trivially-copyable aggregate types.
  - [x] Exercise C++20 `wait`/`notify_one`/`notify_all` for a trivially-copyable
        aggregate with padding through both `std::atomic<T>` and
        `std::atomic_ref<T>`. Different padding bytes must still compare equal,
        an unchanged-value notification must repark, and a changed payload must
        release the waiter. `test-atomic-wait` passes the host concurrency
        runtime, GCC C++20 value-representation oracle, and i686/AMD64 generated
        value-representation checks.

## RCC continuation (2026-10-31, verified scalar virtual-base construction)


## RCC scalability follow-up (2026-10-31, direct-image relocation lookup)



## RCC continuation (2026-10-31, i686 signed atomic-local high constant divmod DWARF)


## RCC continuation (2026-10-31, native Windows #line CI coverage)


## RCC continuation (2026-10-31, variable-width aggregate atomic coverage)


## RCC continuation (2026-10-31, function-local volatile aggregate TLS)


## RCC continuation (2026-10-31, trivial C++ volatile aggregate TLS)


## RCC continuation (2026-11-01, dynamic C++ volatile aggregate TLS)


## RCC continuation (2026-10-31, concurrent C++ aggregate atomics)

# RCC continuation (2026-10-31, clear-padding VLA and aggregate iteration)

# RCC continuation (2026-11-01, zipped independent function parameter packs)

# RCC continuation (2026-11-01, compound zipped function parameter packs)

# RCC continuation (2026-11-01, nested zipped function parameter packs)

# RCC continuation (2026-11-01, mixed zipped function parameter packs)

# RCC continuation (2026-11-01, zipped independent non-type function packs)

# RCC continuation (2026-11-01, zipped template-template function packs)

# RCC continuation (2026-11-01, combined zipped function pack kinds)

# RCC continuation (2026-11-01, namespace prefix substitutions across scopes)

# RCC continuation (2026-11-01, namespace substitutions in function-template signatures)

# RCC continuation (2026-11-01, external member declarations)

# RCC continuation (2026-11-01, external static data members)

## RCC continuation (2026-11-01, converted scalar constructor arguments)

## RCC continuation (2026-11-01, wide aggregate constructor arguments)

## C++ list-initialization follow-up
- [ ] Compare remaining C++20 list-initialization ranking and narrowing
      boundaries with GCC before claiming full conformance. Ordinary candidate
      viability, selected scalar/aggregate list handling, and C++17 fixed-
      underlying enum direct-list initialization are covered by the 2026-11-01
      continuations above.
  - [x] Preserve constant-expression narrowing decisions through conditional
        expressions: evaluate only the selected arm, allow a non-constant call
        in an unselected arm, and check integer-to-integer and
        floating-to-floating conversions against the conditional expression's
        value. GCC C++20, RCC i686/AMD64 generation, and AMD64 runtime agree in
        `test-cxx-list-narrowing`.
  - [x] Rank two `std::initializer_list` overloads by the worst element
        conversion sequence, rather than comparing each element independently.
        GCC chooses `initializer_list<int>` over `initializer_list<short>` for
        `{short, char}` because the worst conversion is a promotion instead of
        a conversion. Correct RCC overload ranking; GCC C++20, RCC i686/AMD64
        generation, AMD64 runtime, and adjacent narrowing/ambiguity diagnostics
        pass in `test-cxx-initializer-list`.
  - [x] Support C++20 braced arguments bound to known- and unknown-bound array
        references. Infer and materialize the initialized bound, rank bounded
        candidates ahead of unknown-bound candidates when appropriate, and
        inspect cv-qualification through array element types. Keep class array
        elements alive through the call and destroy them in reverse order at
        the end of the full-expression; reject binding a temporary array to a
        non-const lvalue reference. GCC C++20, RCC i686/AMD64 assembly and `.ro`,
        AMD64 runtime/destruction order, and negative diagnostic/object absence
        pass in `test-cxx-initializer-list`.
  - [x] Compare finite constant `double`-to-`float` underflow with GCC 13.2:
        positive and negative `1e-50` list initializers are accepted and become
        zero. Preserve the narrowing boundary in
        `test-cxx-list-narrowing` across GCC runtime, RCC i686/AMD64 generation,
        and RCC AMD64 runtime.
  - [x] Compare direct-list initialization of `bool` from `nullptr_t` and
        unscoped enum constants with GCC: `nullptr_t`, enum values 0 and 1 are
        accepted; enum value 2 is rejected as narrowing. The positive runtime
        and exact 27-diagnostic negative checks pass in Windows/POSIX
        `test-cxx-list-narrowing`.
- [ ] Extend integer-constant narrowing if RCC adds supported integer types
      wider than 64 bits, such as GNU `__int128` or a future increase to
      C23 `BITINT_MAXWIDTH`. Current supported C++20 integer types and C23
      `_BitInt` widths are capped at 64 bits; the standard 64-bit upper-bound
      narrowing cases are covered above.

## RCC continuation (2026-11-01, reference-alias inline DWARF)


## RCC continuation (2026-11-01, braced aggregate reference-member lifetime)


## RCC continuation (2026-11-02, C++20 atomic wait/notify runtime integration)

- [ ] Full `<atomic>` type constraints, traits, and remaining constructor/API
      overloads remain open.

## RCC continuation (2026-11-02, ambiguous conversion return diagnostics)


## RCC continuation (2026-11-02, inherited ref-qualified conversions)


## RCC continuation (2026-11-02, template-template partial specialization values)


## RCC continuation (2026-11-02, nested pack and static lifetime regressions)


## RCC continuation (2026-11-02, native-Windows C++ regression fixes)


## RCC continuation (2026-11-02, atomic_ref alignment values)


## RCC continuation (2026-11-02, dependent C++ alignof)


## RCC continuation (2026-11-02, sizeof type completeness)


## RCC continuation (2026-11-02, atomic special-member access constraints)

- [ ] Full overload viability for inherited/defaulted copy/move operations,
      broader type-trait conformance, and the remaining `<atomic>` API surface
      remain open.

## RCC continuation (2026-11-02, Windows shell-safe negative text checks)


## RCC continuation (2026-11-03, class-template member constraints)


## RCC continuation (2026-11-03, class-template member constraint ordering)


## RCC continuation (2026-11-03, C++20 binary64 `long double` atomics)


## RCC continuation (2026-11-03, verified local floating atomics)


## RCC continuation (2026-11-03, C++20 atomic wait API declarations)


## RCC continuation (2026-11-03, C++20 nonvolatile atomic free functions)


## RCC continuation (2026-11-03, nonvolatile atomic free API parity)


## RCC continuation (2026-11-03, `<atomic>` feature-test macros)


## RCC continuation (2026-11-03, C++17 `<atomic>` compatibility)


## RCC continuation (2026-11-03, C++20 lock-free atomic aliases)


## RCC continuation (2026-11-03, C++20 `atomic_flag::test` API)


## RCC continuation (2026-11-03, `std::atomic` default memory-order APIs)


## RCC continuation (2026-11-03, function-pointer `static_cast` type-ids)


## RCC continuation (2026-11-03, atomic member default memory-order APIs)


## RCC continuation (2026-11-03, C++20 atomic_ref availability and explicit construction)


## RCC continuation (2026-11-03, atomic pointer arithmetic constraints)


## RCC continuation (2026-11-03, inherited defaulted assignment fallback)


## RCC continuation (2026-11-03, defaulted copy assignment expansion)

- [ ] Complete remaining inherited assignment overload viability and related
      type-trait coverage.
  - [x] Preserve argument cv qualifiers not supplied by a `const T&` pattern
        during function-template deduction, including `const volatile int&`.
        Verify ordinary, constrained, and inherited `operator=` viability with
        GCC C++20 and RCC i686/AMD64 `__is_assignable` checks in
        `test-atomic-private-access`.
  - [x] Verify inherited lvalue- and rvalue-ref-qualified `operator=` viability
        against the assignment expression's object value category. GCC C++20
        syntax checks and RCC i686/AMD64 compilation pass in
        `cxx_atomic_private_access_traits.cpp`.
  - [x] Preserve the destination class type of compiler-normalized default
        initializers when semantic analysis revisits extended virtual-base
        subobjects. Do not reinterpret these internal plans as source aggregate
        lists or run constructor selection on them. The existing extended-base
        cases in `cxx_inherited_defaulted_assignment_fallback.cpp` pass GCC
        C++20 checks, RCC i686/AMD64 compilation, and x64 `-O0`/`-O2` execution
        through `make test-atomic-private-access`.

## RCC continuation (2026-11-03, inherited overloaded-operator using-declarations)


## RCC continuation (2026-11-03, inherited deleted assignment candidate sets)


## RCC continuation (2026-11-03, primary vtable layout regression gate)


## RCC continuation (2026-11-03, deterministic preprocessor test quoting)


## RCC continuation (2026-11-03, native Windows `#line` regression)


## RCC continuation (2026-11-03, static reference lifetime test oracle)


## RCC continuation (2026-11-03, dynamic frame-backed mutable-local DWARF)


## RCC continuation (2026-11-03, comma-valued inline-local initializer DWARF)


## RCC continuation (2026-11-03, conditional-valued inline-local DWARF)


## RCC continuation (2026-11-04, structural class function-template NTTPs)

- [ ] Full structural non-type argument equivalence, remaining legal member
      layouts, structural packs, untested union-array extents and ranks, and
      unsupported C++20 forms remain open. Direct array rank coverage is
      tracked below.
  - [x] Collect pointer values from direct and nested pointer-bearing active
        union alternatives into fixed-width structural value records, preserve
        pointer identity in typeinfo keys, and match GCC Itanium mangling for
        non-null and null pointers. Preserve lvalue identity for address
        operands during optimization, so constexpr target objects remain
        addressable instead of becoming scalar literals. Verify non-null
        pointer reads from direct and nested alternatives in explicit/deduced
        NTTPs, exact GCC symbols, host execution, i686/AMD64 output, and 42
        verified-backend functions with zero fallback at `-O0`/`-O2` in
        `test-cxx-function-template-structural-nontype`. The overload,
        constexpr pointer/aggregate, and `test-optimize` gates also pass.
  - [x] Preserve the active scalar union member when it is a direct public
        subobject of a structural class. Recurse through explicit/deduced
        template arguments, Itanium value mangling, typeinfo identity, and
        member reads. The focused gate verifies positional/designated
        equivalence, both active alternatives, exact GCC symbols, host
        execution, and 19 fallback-free verified functions at `-O0`/`-O2` for
        i686/AMD64.
  - [x] Collect active scalar union alternatives from each element of a
        fixed-bound array member in a structural class, including a
        two-dimensional array. Preserve every array index through member
        substitution, packed-value layout,
        typeinfo identity, and Itanium mangling. Explicit/deduced calls, both
        active alternatives, positional/designated initialization, exact GCC
        symbols, host execution, and 27 fallback-free verified functions at
        `-O0`/`-O2` for i686/AMD64 pass in
        `test-cxx-function-template-structural-nontype`.
  - [x] Accept active union alternatives that are public structural classes
        containing one or more pointer-free scalar leaves. Store a fixed-width
        value record based on the largest alternative, pad smaller active
        alternatives, recursively collect and read nested fields, preserve
        typeinfo identity, and match GCC's Itanium union-member encoding. Verify
        a two-leaf class alternative and a smaller scalar alternative, positional
        and designated nested initialization, explicit/deduced arguments, strict
        GCC C++20, exact symbols, host execution, and 30 fallback-free verified
        functions at `-O0`/`-O2` for i686/AMD64 in
        `test-cxx-function-template-structural-nontype`.
  - [x] Verify three-dimensional fixed-bound arrays of structural union
        elements, including member reads through all three indices, mixed active
        alternatives, explicit and deduced NTTPs, strict GCC C++20 checks, exact
        Itanium symbols, host execution, and 32 fallback-free verified functions
        at `-O0`/`-O2` for i686/AMD64 in
        `test-cxx-function-template-structural-nontype`.
  - [x] Verify four-dimensional 2x2x2x2 arrays of structural union elements,
        including mixed active alternatives and reads through all four indices.
        Explicit designated and deduced positional NTTPs match exact GCC
        symbols; host execution, i686/AMD64 output, and 50 fallback-free
        verified-backend functions at `-O0` and `-O2` pass in
        `test-cxx-function-template-structural-nontype`.
  - [x] Verify a five-dimensional `[2][1][1][1][2]` array of structural union
        elements with mixed active alternatives and reads through all five
        indices. Supply explicit and deduced NTTP values through an ordinary
        constexpr aggregate-returning function, resolving its callee and
        rebuilding nested active union members during constant evaluation.
        Exact GCC Itanium symbols match. Strict GCC C++20, host execution,
        i686/AMD64 output, and all 71 verified-backend functions at `-O0`/`-O2`
        pass with zero fallback in
        `test-cxx-function-template-structural-nontype`. Other rank-five and
        rank-six extents, and ranks outside the tested 1–11 and 65 cases, remain
        open.
  - [x] Verify six-dimensional `[2][1][1][1][1][2]` arrays of structural union
        elements with mixed active alternatives and member reads through all
        six indices. Cover explicit and deduced NTTPs, strict GCC/Clang C++20,
        exact Itanium symbols, host execution, i686/AMD64 generation, and all
        90 verified-backend functions at `-O0`/`-O2` with zero fallback in the
        Windows/POSIX structural-NTTP gates.
  - [x] Verify the alternate six-dimensional `[1][2][2][1][2][1]` structural
        union-array extent with reads through all six indices and eight scalar
        leaves. Explicit/deduced NTTPs match exact GCC symbols; strict GCC C++20,
        host execution, i686/AMD64 generation, and all three verified-backend
        functions at `-O0`/`-O2` pass with zero fallback in the Windows/POSIX
        structural-NTTP gates.
  - [x] Support direct `float` and `double` union alternatives in structural
        NTTPs. Preserve their IEEE bit patterns through collection, packed value
        records, member reads, and Itanium floating-literal encoding. Verify
        explicit `float` and deduced `double` arguments against strict GCC C++20,
        exact symbols, host execution, and 34 fallback-free verified functions
        at `-O0`/`-O2` for i686/AMD64 in
        `test-cxx-function-template-structural-nontype`.
  - [x] Support a one-dimensional fixed-bound integer array as an active
        structural union alternative. Collect every element, pad its fixed-size
        value record, preserve it through Itanium mangling and typeinfo identity,
        and substitute indexed member reads. Verify positional/designated
        initialization, explicit/deduced NTTPs, exact GCC symbols, host
        execution, and 37 fallback-free verified functions at `-O0`/`-O2` for
        i686/AMD64 in `test-cxx-function-template-structural-nontype`.
  - [x] Support two-dimensional fixed-bound integer arrays as active structural
        union alternatives. Collect all four elements in row-major order,
        preserve the array layout in Itanium mangling and typeinfo identity, and
        substitute reads using both indices. Designated explicit and positional
        deduced arguments pass exact GCC symbols, strict C++20 checks, host
        execution, and 44 fallback-free verified-backend functions at `-O0` and
        `-O2` for i686/AMD64 in
        `test-cxx-function-template-structural-nontype`.
  - [x] Support three-dimensional fixed-bound integer arrays as active
        structural union alternatives. Collect all eight elements in row-major
        order, preserve the array layout in Itanium mangling and typeinfo
        identity, and substitute reads using all three indices. Designated
        explicit and positional deduced arguments pass exact GCC symbols, strict
        C++20 checks, host execution, i686/AMD64 output, and 46 fallback-free
        verified-backend functions at `-O0` and `-O2` in
        `test-cxx-function-template-structural-nontype`.
  - [x] Support a four-dimensional fixed-bound integer array as an active
        structural union alternative. Collect all 16 elements in row-major
        order, preserve the layout in Itanium mangling and typeinfo identity,
        and substitute indexed reads through all four dimensions. Designated
        explicit and positional deduced arguments pass exact GCC symbols, strict
        C++20 checks, host execution, i686/AMD64 output, and 52 fallback-free
        verified-backend functions at `-O0` and `-O2` in
        `test-cxx-function-template-structural-nontype`.
  - [x] Preserve zero-leaf counts for arrays of empty structural classes.
        Do not reject a fixed-bound array merely because each element contributes
        no scalar leaves; retain the correct count while collecting a derived
        structural NTTP with empty base/member arrays. The original derived-value
        assertions pass again in the strict C++20, host, exact-symbol, and
        verified-backend matrix.
  - [x] Support a five-dimensional fixed-bound integer array as an active
        structural union alternative. Collect all 32 elements in row-major
        order and substitute reads through all five indices in explicit and
        deduced NTTPs. GCC C++20, exact GCC Itanium symbols, RCC/GCC host
        execution, i686/AMD64 output, and all 54 verified-backend functions with
        zero fallback at `-O0`/`-O2` pass in
        `test-cxx-function-template-structural-nontype`.
  - [x] Support a six-dimensional `[2][1][1][1][1][2]` integer array as an
        active structural union alternative. Substitute reads through all six
        indices in designated explicit and deduced positional NTTPs, and forward
        the deduced structural value as an explicit argument to another function
        template. Preserve the packed class value during dependent-call
        substitution and reject an incompatible integer NTTP target. Strict GCC
        C++20, exact required Itanium symbols, RCC/GCC host execution,
        i686/AMD64 output, and all three verified-backend functions with zero
        fallback at `-O0`/`-O2` pass in the Windows and POSIX
        `test-cxx-function-template-structural-nontype` gates.
  - [x] Resolve namespace-scope `constexpr` structural-class object names
        through their constant initializers when used as explicit or deduced
        function-template NTTPs. Verify that named and direct aggregate forms
        share the same specialization values; strict GCC C++20, exact Itanium
        symbols, RCC/GCC host execution, i686/AMD64 output, and all 54 verified
        functions with zero fallback at `-O0`/`-O2` pass in
        `test-cxx-function-template-structural-nontype`.
  - [x] Support a fixed-bound array of object pointers as a direct structural
        class member. Preserve both pointer leaves through explicit and deduced
        NTTP collection, read both indexed elements and the adjacent scalar,
        and verify designated and positional values against exact GCC Itanium
        symbols. Strict C++20, RCC/GCC host execution, i686/AMD64 output, and
        all 56 verified-backend functions with zero fallback at `-O0`/`-O2`
        pass in `test-cxx-function-template-structural-nontype`.
  - [x] Preserve binary64 `long double` values in direct structural-class
        members, not only active union alternatives. Verify explicit and
        deduced NTTP member reads, strict GCC C++20, exact `-mlong-double-64`
        and RCC Itanium symbols, host execution, i686/AMD64 output, and all 58
        verified-backend functions with zero fallback at `-O0`/`-O2` in
        `test-cxx-function-template-structural-nontype`.
  - [x] Collect binary64 `long double` leaves from a fixed-bound array member
        in a structural-class NTTP, preserve their order, and substitute both
        indexed reads for explicit and deduced values. Verify strict GCC C++20,
        exact `-mlong-double-64` and RCC Itanium symbols, host execution,
        i686/AMD64 output, and all 60 verified-backend functions with zero
        fallback at `-O0`/`-O2` in
        `test-cxx-function-template-structural-nontype`.
  - [x] Apply a structural class member's default member initializer when an
        explicit designated or deduced positional NTTP aggregate omits that
        member. Verify both resulting values, strict GCC C++20, exact GCC/RCC
        Itanium symbols, host execution, i686/AMD64 output, and all 62
        verified-backend functions with zero fallback at `-O0`/`-O2` in
        `test-cxx-function-template-structural-nontype`.
  - [x] Accept C++20 parenthesized aggregate initialization as an explicit or
        deduced structural-class NTTP value. Preserve the initialized member
        values and match exact GCC Itanium symbols; strict GCC C++20, host
        execution, i686/AMD64 output, and all 64 verified-backend functions
        with zero fallback at `-O0`/`-O2` pass in
        `test-cxx-function-template-structural-nontype`.
  - [x] Treat structural classes with user-provided `constexpr` constructors
        as legal C++20 structural types. Select and evaluate the constructor for
        functional-cast NTTP values, then encode the initialized public
        subobjects for explicit and deduced arguments. Exact GCC Itanium symbols,
        GCC/RCC host execution, i686/AMD64 output, and all 67 verified-backend
        functions with zero fallback at `-O0`/`-O2` pass in
        `test-cxx-function-template-structural-nontype` on Windows and POSIX.
  - [x] Preserve RinOS binary64 `long double` as a distinct active structural
        union value. Verify explicit/deduced member reads and exact Itanium
        floating-value symbols against GCC's `-mlong-double-64` ABI oracle.
        Host execution, i686/AMD64 output, and 48 verified-backend functions
        with zero fallback at `-O0` and `-O2` pass in
        `test-cxx-function-template-structural-nontype`.

## RCC continuation (2026-11-04, binary64 long-double typeinfo identity)


## RCC continuation (2026-11-04, dependent member-template NTTP substitution)


## RCC continuation (2026-11-04, host execution of aggregate atomic fallbacks)


## RCC continuation (2026-11-04, verified aggregate and union value initialization)


## RCC continuation (2026-11-04, C++ default-member-initializer call ABI)


## RCC continuation (2026-11-04, union-valued structural NTTP packs)


## RCC continuation (2026-11-04, constexpr destructors in structural NTTPs)


## RCC continuation (2026-11-04, bit-field union NTTPs)


## RCC continuation (2026-11-04, seven-dimensional structural NTTP arrays)

## RCC continuation (2026-11-04, eight-dimensional structural NTTP arrays)

## RCC continuation (2026-11-04, nine-dimensional structural NTTP arrays)

## RCC continuation (2026-11-04, ten-dimensional structural NTTP arrays)

## RCC continuation (2026-11-04, eleven-dimensional structural NTTP arrays)


## RCC continuation (2026-11-04, dynamically growing array declarators)


## RCC continuation (2026-11-04, optimized const-scalar DWARF storage)


## RCC continuation (2026-11-05, signed atomic stores in i686 divmod DWARF)


## RCC continuation (2026-11-06, mixed named/temporary conditional xvalue arms)


## RCC continuation (2026-11-05, nested conditional xvalue plan verification)


## RCC continuation (2026-11-05, C++20 floating atomic RMW API)


## RCC continuation (2026-11-05, constexpr function-template aggregate NTTP factories)


## RCC continuation (2026-11-05, pointer arguments in constexpr aggregate NTTP factories)

- [ ] Broader constexpr pointer-provenance, floating-point, and aggregate
      cases remain open.

## RCC continuation (2026-11-05, array-element pointers in constexpr aggregate NTTP factories)


## RCC continuation (2026-11-05, static member addresses in constexpr aggregate NTTP factories)


## RCC continuation (2026-11-05, array-member element addresses in constexpr aggregate NTTP factories)


## RCC continuation (2026-11-05, constexpr pointer variables in aggregate NTTP factories)


## RCC continuation (2026-11-05, dependent wide class-template NTTP deduction)


## RCC continuation (2026-11-05, dependent value after template-template deduction)


## RCC continuation (2026-11-05, constrained template-template arguments)


## RCC continuation (2026-11-05, C++20 floating-point NTTPs)


## RCC continuation (2026-11-05, header-unit macro undef propagation)


## RCC continuation (2026-11-05, structural floating-point NTTPs)


## RCC continuation (2026-11-05, nested C++20 header-unit import graphs)


## RCC continuation (2026-11-05, host-isolated C++ test runtime objects)


## RCC release-readiness audit (2026-11-05)

The current source, regression targets, and `.github/workflows/ci.yml` show
these as implemented subsets rather than completed product claims:

- C++20 has bounded named-module import/export/partition and transitive
  header-unit implementations. `test-cxx-modules` covers named modules,
  partitions, multi-unit linking on i686/x86-64, and unsupported-boundary
  diagnostics. It is part of `CXX_REGRESSION_TARGETS`, so `test-cxx` and the
  production CI jobs run it; full module semantics and coroutines remain open.
- Typed SSA, MIR, optimization passes, and verified object emission are live
  production paths. `-fverified-backend` remains opt-in and unsupported
  functions can fall back; full aggregate/vector/exception lowering remains
  open.
- DWARF line/info/frame and many type/location forms are implemented,
  including inline-origin ranges and bounded location lists. General optimized
  register/piece lifetime tracking, remaining computed i686 divmod expressions,
  and general CFI coverage remain open.
- Bounded scalar inlining, DCE/CSE/GVN, strength reduction, LICM, and loop
  unrolling exist. General loop transformations and cost-aware/interprocedural
  inlining remain open.
- Stage-two host-runner bootstrap is tested; it does not prove native RinOS
  self-host execution.


Continue in this order:

- [ ] Extend DWARF location/lifetime and CFI coverage across optimized register
      and multi-piece values.
- [ ] Reduce verified-backend fallback for aggregate, vector, and exception
      lowering; keep per-target fallback counts in regression gates.
- [ ] Extend optimizer coverage beyond bounded loop transformations and
      scalar interprocedural inlining.
- [ ] Complete C++20 module semantics and coroutine support, with GCC/Clang
      comparisons and explicit diagnostics until each form is implemented.
- [ ] Prepare reproducible native RinOS self-host bootstraps; keep actual
      target-system execution as separate hardware validation.

## RCC continuation (2026-11-06, computed global i686 unsigned divmod DWARF)


## RCC continuation (2026-11-06, computed TLS i686 unsigned divmod DWARF)


## RCC continuation (2026-11-06, C++ module reachability)


## RCC continuation (2026-11-06, typed-SSA i686 64-bit atomic compound assignment)


## RCC continuation (2026-11-06, volatile automatic atomic RMW i686 DWARF)


## RCC continuation (2026-11-06, C VLA with C++ array vtable lowering)


## RCC continuation (2026-11-06, inherited lvalue-ref-qualified conversions)


## RCC continuation (2026-11-06, unsupported literal escapes)

## RCC continuation (2026-11-06, C wide multichar constants)

## RCC continuation (2026-11-06, C23 UTF-8 character constants)

## RCC continuation (2026-11-06, C VLA verified lowering)

## RCC continuation (2026-11-07, unsigned atomic-load i686 divmod DWARF)


## RCC continuation (2026-11-07, unsigned global-reference alias i686 divmod DWARF)


## RCC continuation (2026-11-07, unsigned volatile i686 divmod DWARF)


## RCC continuation (2026-11-07, unsigned static-reference alias i686 divmod DWARF)


## RCC continuation (2026-11-07, unsigned automatic reference aliases to TLS)


## RCC continuation (2026-11-07, unsigned atomic RMW i686 divmod DWARF)


## RCC continuation (2026-11-07, C++ global initializer priority)


## RCC continuation (2026-11-07, C++20 `co_return` promise diagnostics)


## RCC continuation (2026-11-07, C/C++ syntax-only and coroutine sema)

- [ ] Complete the remaining coroutine interaction shapes: throwing cleanup
      combinations during resume-time body exception unwinding; and
      additional nested/multiple-await expression, value, and i686 wide-scalar
      forms. Finish SDK
      `<coroutine>`/`generator` header integration as well: the current direct
      header compile reaches C++20 constructs in `libcxx/concepts.h` that still
      fail during dependent `decltype` and constrained member parsing. Keep each
      fail-closed shape open until parsing, lowering, and runtime behavior pass.

## C++ class-scope static assertions

- [ ] **RCC-CXX-CLASS-SCOPE-STATIC-ASSERT-01 / P2 / M** — Complete class-scope
      `static_assert` lookup and template semantics for dependent static member
      values, non-static member/type names, access control, and substitution of
      referenced class members. The current support handles ordinary constant
      expressions and direct type/non-type template parameters, but must not
      accept or reject member-dependent assertions based on the primary
      template declaration. **Acceptance:** positive and negative cases for
      member references and dependent specializations on i686 and x86_64.
