#pragma once

#include "lowering_context.hpp"

class OopAndInterfacePhase {
public:
    explicit OopAndInterfacePhase(LoweringContext& ctx) : ctx_(ctx) {}
    void run(FileProgram* program);

private:
    LoweringContext& ctx_;
    int lambda_counter_ = 0;
    std::vector<std::unique_ptr<Node>> pending_decls_;
    std::unordered_map<std::string, std::string> active_capture_fields_; // capName -> envFieldName
    std::unordered_map<std::string, bool> active_capture_by_ref_;

    bool hasZeroArgConstructor(const std::string& structName) const;
    std::unique_ptr<Stmt> buildDefaultCtorCallStmt(const std::string& structName, std::unique_ptr<Expr> targetPtrExpr);
    void injectFieldDefaultConstructors(Function* ctorFn, StructDef* st, const std::string& mangledStructName);

    std::unique_ptr<Type> inferCaptureFieldType(const Expr::LambdaCapture& cap, Function* currentFunc);
    std::string inferCaptureFieldIrType(const Expr::LambdaCapture& cap, Function* currentFunc);
    void rewriteCapturesInStmt(Stmt* stmt, const std::string& envParamName, const std::unordered_map<std::string, bool>& captureByRef);
    std::unique_ptr<Expr> lowerLambdaExpr(Expr* expr, Function* currentFunc, std::vector<std::unique_ptr<Stmt>>& prefixStmts);

    void lowerParamDefaultInits(std::vector<Function::Param>& params, std::vector<std::unique_ptr<Stmt>>& prefixStmts);
    std::unique_ptr<Function> lowerConstructorToFunction(Constructor* ctor, const std::string& mangledStructName);
    std::unique_ptr<Function> lowerDestructorToFunction(Destructor* dtor, const std::string& mangledStructName);
    void prepareStructMethod(Function* mfn, const std::string& mangledStructName);
    void emitInterfaceSupportDecls(const LoweringContext::InterfaceMeta& meta, std::vector<std::unique_ptr<Node>>& outDecls);
    void emitStructVtableInstance(const std::string& mangledStructName, const std::string& ifaceName, std::vector<std::unique_ptr<Node>>& outDecls);
    void collectAndLowerDirectConstructors(std::unique_ptr<Expr>& expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts);

    void lowerArrowInPostfix(Expr* expr);
    bool tryLowerInterfaceAssign(Expr* assignExpr, std::vector<std::unique_ptr<Stmt>>& outStmts);
    bool tryLowerInterfaceMethodCall(Expr* postfixExpr);
    void collectAndLowerInterfaceCallArgs(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts);

    void lowerExpr(Expr* expr);
    void lowerStmt(Stmt* stmt, Function* currentFunc);
    void lowerFunction(Function* func);
};
