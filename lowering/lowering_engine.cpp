#include "phase0_decorators_and_wrappers.cpp"
#include "lowering_engine.hpp"

void LoweringEngine::lowerProgram(FileProgram* program) {
    if (!program) return;

    ctx_.reset();

    DecoratorAndWrapperPhase phase0;
    phase0.run(program);

    NameAndTypePhase phase1(ctx_);
    phase1.run(program);

    OopAndInterfacePhase phase2(ctx_);
    phase2.run(program);

    MemoryAndSugarPhase phase3(ctx_);
    phase3.run(program);

    ExceptionPhase phase4(ctx_);
    phase4.run(program);
}

void lowerAST(FileProgram* program) {
    LoweringEngine engine;
    engine.lowerProgram(program);
}
