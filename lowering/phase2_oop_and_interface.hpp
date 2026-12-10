#pragma once

#include "lowering_context.hpp"

class OopAndInterfacePhase {
public:
    explicit OopAndInterfacePhase(LoweringContext& ctx) : ctx_(ctx) {}
    void run(FileProgram* program);

private:
    LoweringContext& ctx_;

    std::unique_ptr<Function> lowerConstructorToFunction(Constructor* ctor, const std::string& mangledStructName);
    std::unique_ptr<Function> lowerDestructorToFunction(Destructor* dtor, const std::string& mangledStructName);
    void prepareStructMethod(Function* mfn, const std::string& mangledStructName);
    void emitInterfaceSupportDecls(const LoweringContext::InterfaceMeta& meta, std::vector<std::unique_ptr<Node>>& outDecls);
    void emitStructVtableInstance(const std::string& mangledStructName, const std::string& ifaceName, std::vector<std::unique_ptr<Node>>& outDecls);

    void lowerArrowInPostfix(Expr* expr);
    bool tryLowerInterfaceAssign(Expr* assignExpr, std::vector<std::unique_ptr<Stmt>>& outStmts);
    bool tryLowerInterfaceMethodCall(Expr* postfixExpr);
    void collectAndLowerInterfaceCallArgs(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts);

    void lowerExpr(Expr* expr);
    void lowerStmt(Stmt* stmt, Function* currentFunc);
    void lowerFunction(Function* func);
};
