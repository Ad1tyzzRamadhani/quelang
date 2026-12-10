#pragma once

#include "lowering_context.hpp"
#include "phase1_name_and_type.hpp"
#include "phase2_oop_and_interface.hpp"
#include "phase3_memory_and_sugar.hpp"
#include "phase4_exception.hpp"

class LoweringEngine {
public:
    void lowerProgram(FileProgram* program);

private:
    LoweringContext ctx_;
};

void lowerAST(FileProgram* program);
