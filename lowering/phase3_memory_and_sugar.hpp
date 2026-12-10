#pragma once

#include "lowering_context.hpp"

class MemoryAndSugarPhase {
public:
    explicit MemoryAndSugarPhase(LoweringContext& ctx) : ctx_(ctx) {}
    void run(FileProgram* program);

private:
    LoweringContext& ctx_;

    void lowerNewExpr(Expr* expr);
    void lowerDropStmt(Stmt* stmt);
    void lowerWipeStmt(Stmt* stmt);
    void lowerForInStmt(Stmt* stmt);
    void collectAndLowerCoalesceInExpr(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts);
    void lowerStmtList(std::vector<std::unique_ptr<Stmt>>& stmts);

    void lowerExpr(Expr* expr);
    void lowerStmt(Stmt* stmt);
    void lowerFunction(Function* func);
};
