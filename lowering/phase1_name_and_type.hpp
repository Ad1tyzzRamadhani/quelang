#pragma once

#include "lowering_context.hpp"

class NameAndTypePhase {
public:
    explicit NameAndTypePhase(LoweringContext& ctx) : ctx_(ctx) {}
    void run(FileProgram* program);

private:
    LoweringContext& ctx_;

    void collectNamespaceSymbols(NamespaceDecl* ns, const std::string& fullPrefix);
    void resolveTypeNs(Type* t);
    void resolveExprNs(Expr* expr);
    void resolveStmtNs(Stmt* stmt);
    void flattenNodeWithNs(Node* node, std::vector<std::unique_ptr<Node>>& outDecls);
};
