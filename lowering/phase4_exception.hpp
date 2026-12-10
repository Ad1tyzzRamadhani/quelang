#pragma once

#include "lowering_context.hpp"

class ExceptionPhase {
public:
    explicit ExceptionPhase(LoweringContext& ctx) : ctx_(ctx) {}
    void run(FileProgram* program);

private:
    LoweringContext& ctx_;

    bool endsWithReturnStmt(const Stmt* s) const;
    void injectErrSlotInExpr(Expr* expr, const std::string& slotName);
    bool consumeTryAndInjectSlot(Expr* expr, const std::string& slotName);
    bool tryHandleStmtInDo(Stmt* s, const std::string& slotName);

    void lowerExpr(Expr* expr);
    void lowerStmt(Stmt* stmt);
    void lowerFunction(Function* func);
};
