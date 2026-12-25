#include "phase3_memory_and_sugar.hpp"

void MemoryAndSugarPhase::lowerNewExpr(Expr* expr) {
    if (!expr || expr->kind != Expr::Kind::New) return;

    if (expr->new_expr.type && !expr->new_expr.type->parts.empty()) {
        std::string resolved = ctx_.resolveQualifiedParts(expr->new_expr.type->parts);
        expr->new_expr.type->parts = {resolved};
        expr->new_expr.type->is_absolute = false;
    }

    for (auto& a : expr->new_expr.args) lowerExpr(a.get());
    for (auto& d : expr->new_expr.array_dims) lowerExpr(d.get());

    std::string typeName = (expr->new_expr.type && !expr->new_expr.type->parts.empty())
        ? expr->new_expr.type->parts.back() : "";
    std::string resolvedStruct = ctx_.resolveKnownStructName(typeName);
    if (!resolvedStruct.empty()) typeName = resolvedStruct;

    bool isArrayAlloc = !expr->new_expr.array_dims.empty();
    bool isByteSizeAlloc = !isArrayAlloc &&
        (expr->new_expr.alloc_size != nullptr ||
         (typeName.empty() && expr->new_expr.args.size() == 1));

    if (isByteSizeAlloc) {
        std::unique_ptr<Expr> sizeArg;
        if (expr->new_expr.alloc_size) {
            auto litExpr = std::make_unique<Expr>();
            litExpr->kind = Expr::Kind::Literal;
            litExpr->file = expr->new_expr.alloc_size->file;
            litExpr->line_start = expr->new_expr.alloc_size->line_start;
            litExpr->column_start = expr->new_expr.alloc_size->column_start;
            litExpr->literal = std::make_unique<Literal>(*expr->new_expr.alloc_size);
            sizeArg = std::move(litExpr);
        } else {
            sizeArg = std::move(expr->new_expr.args[0]);
        }

        auto callAlloc = std::make_unique<Expr>();
        callAlloc->kind = Expr::Kind::Postfix;
        callAlloc->postfix.base = ctx_.makeIdentExpr("__qalloc", false);

        Expr::PostfixOp callOp;
        callOp.kind = Expr::PostfixOp::Kind::Call;
        callOp.args.push_back(std::move(sizeArg));
        callAlloc->postfix.ops.push_back(std::move(callOp));

        auto castExpr = std::make_unique<Expr>();
        castExpr->kind = Expr::Kind::Cast;
        castExpr->cast.base = std::move(callAlloc);

        auto targetType = std::make_unique<Type>();
        targetType->base = std::make_unique<QualifiedName>();
        targetType->base->parts = {"ptr"};
        castExpr->cast.target = std::move(targetType);

        *expr = std::move(*castExpr);
        return;
    }

    if (!isArrayAlloc) {
        auto targetTypeObj = std::make_unique<Type>();
        targetTypeObj->base = std::make_unique<QualifiedName>();
        targetTypeObj->base->parts = {typeName.empty() ? "ptr" : typeName};
        size_t baseSize = ctx_.sizeofType(targetTypeObj.get());

        auto callAlloc = std::make_unique<Expr>();
        callAlloc->kind = Expr::Kind::Postfix;
        callAlloc->postfix.base = ctx_.makeIdentExpr("__qalloc", false);

        Expr::PostfixOp callOp;
        callOp.kind = Expr::PostfixOp::Kind::Call;

        auto sizeLit = std::make_unique<Expr>();
        sizeLit->kind = Expr::Kind::Literal;
        sizeLit->literal = std::make_unique<Literal>();
        sizeLit->literal->kind = Literal::Kind::Number;
        sizeLit->literal->value = std::to_string(baseSize);

        callOp.args.push_back(std::move(sizeLit));
        callAlloc->postfix.ops.push_back(std::move(callOp));

        auto castExpr = std::make_unique<Expr>();
        castExpr->kind = Expr::Kind::Cast;
        castExpr->cast.base = std::move(callAlloc);

        auto targetType = std::make_unique<Type>();
        targetType->base = std::make_unique<QualifiedName>();
        targetType->base->parts = {typeName.empty() ? "ptr" : typeName};
        TypeModifier pMod;
        pMod.kind = TypeModifier::Kind::Pointer;
        targetType->modifiers.push_back(std::move(pMod));
        castExpr->cast.target = std::move(targetType);

        *expr = std::move(*castExpr);
    } else {
        auto targetTypeObj = std::make_unique<Type>();
        targetTypeObj->base = std::make_unique<QualifiedName>();
        targetTypeObj->base->parts = {typeName.empty() ? "ptr" : typeName};
        size_t baseSize = ctx_.sizeofType(targetTypeObj.get());

        auto callAllocArray = std::make_unique<Expr>();
        callAllocArray->kind = Expr::Kind::Postfix;
        callAllocArray->postfix.base = ctx_.makeIdentExpr("__qalloc_array", false);

        Expr::PostfixOp callOp;
        callOp.kind = Expr::PostfixOp::Kind::Call;
        callOp.args.push_back(ctx_.cloneExpr(expr->new_expr.array_dims[0].get()));

        auto sizeLit = std::make_unique<Expr>();
        sizeLit->kind = Expr::Kind::Literal;
        sizeLit->literal = std::make_unique<Literal>();
        sizeLit->literal->kind = Literal::Kind::Number;
        sizeLit->literal->value = std::to_string(baseSize);
        callOp.args.push_back(std::move(sizeLit));

        callAllocArray->postfix.ops.push_back(std::move(callOp));

        auto castExpr = std::make_unique<Expr>();
        castExpr->kind = Expr::Kind::Cast;
        castExpr->cast.base = std::move(callAllocArray);

        auto targetType = std::make_unique<Type>();
        targetType->base = std::make_unique<QualifiedName>();
        targetType->base->parts = {typeName.empty() ? "ptr" : typeName};

        TypeModifier pMod1;
        pMod1.kind = TypeModifier::Kind::Pointer;
        targetType->modifiers.push_back(std::move(pMod1));

        TypeModifier pMod2;
        pMod2.kind = TypeModifier::Kind::Pointer;
        targetType->modifiers.push_back(std::move(pMod2));

        castExpr->cast.target = std::move(targetType);

        *expr = std::move(*castExpr);
    }
}

// Helper lokal di phase3_memory_and_sugar.cpp
static std::unique_ptr<Expr> buildNewCtorCallExpr(
    LoweringContext& ctx,
    const std::string& structName,
    std::unique_ptr<Expr> targetPtrExpr,
    std::vector<std::unique_ptr<Expr>>& args
) {
    auto callExpr = std::make_unique<Expr>();
    callExpr->kind = Expr::Kind::Postfix;
    callExpr->postfix.base = ctx.makeIdentExpr(structName + "_construct", false);

    Expr::PostfixOp callOp;
    callOp.kind = Expr::PostfixOp::Kind::Call;
    callOp.args.push_back(std::move(targetPtrExpr));
    for (auto& a : args) {
        callOp.args.push_back(std::move(a));
    }
    callExpr->postfix.ops.push_back(std::move(callOp));
    return callExpr;
}

void MemoryAndSugarPhase::lowerDropStmt(Stmt* stmt) {
    if (!stmt || stmt->kind != Stmt::Kind::Drop) return;

    std::string targetVarName = "";
    if (stmt->drop_stmt.expr && stmt->drop_stmt.expr->kind == Expr::Kind::Ident &&
        stmt->drop_stmt.expr->ident && !stmt->drop_stmt.expr->ident->parts.empty()) {
        targetVarName = stmt->drop_stmt.expr->ident->parts.back();
    }

    auto targetExpr1 = ctx_.cloneExpr(stmt->drop_stmt.expr.get());
    auto targetExpr2 = ctx_.cloneExpr(stmt->drop_stmt.expr.get());

    lowerExpr(stmt->drop_stmt.expr.get());

    auto blockStmt = std::make_unique<Stmt>();
    blockStmt->kind = Stmt::Kind::Block;

    std::string stType = ctx_.inferExprStructType(stmt->drop_stmt.expr.get());
    if (!stType.empty() && ctx_.struct_has_dtor_.count(stType) && !targetVarName.empty()) {
        auto dtorCall = ctx_.makeDestructCallStmt(targetVarName, stType);
        blockStmt->block.stmts.push_back(std::move(dtorCall));
        *stmt = std::move(*blockStmt);
        return;
    }

    auto freeCall = std::make_unique<Expr>();
    freeCall->kind = Expr::Kind::Postfix;
    freeCall->postfix.base = ctx_.makeIdentExpr("__qfree", false);

    Expr::PostfixOp freeCallOp;
    freeCallOp.kind = Expr::PostfixOp::Kind::Call;
    freeCallOp.args.push_back(std::move(stmt->drop_stmt.expr));
    freeCall->postfix.ops.push_back(std::move(freeCallOp));

    auto freeStmt = std::make_unique<Stmt>();
    freeStmt->kind = Stmt::Kind::ExprStmt;
    freeStmt->expr_stmt = std::move(freeCall);
    blockStmt->block.stmts.push_back(std::move(freeStmt));

    auto wipeCall = std::make_unique<Expr>();
    wipeCall->kind = Expr::Kind::Postfix;
    wipeCall->postfix.base = ctx_.makeIdentExpr("__qwipe", false);

    Expr::PostfixOp wipeCallOp;
    wipeCallOp.kind = Expr::PostfixOp::Kind::Call;
    wipeCallOp.args.push_back(std::move(targetExpr1));

    auto sizeLit = std::make_unique<Expr>();
    sizeLit->kind = Expr::Kind::Literal;
    sizeLit->literal = std::make_unique<Literal>();
    sizeLit->literal->kind = Literal::Kind::Number;
    sizeLit->literal->value = "8";
    wipeCallOp.args.push_back(std::move(sizeLit));

    wipeCall->postfix.ops.push_back(std::move(wipeCallOp));

    auto wipeStmt = std::make_unique<Stmt>();
    wipeStmt->kind = Stmt::Kind::ExprStmt;
    wipeStmt->expr_stmt = std::move(wipeCall);
    blockStmt->block.stmts.push_back(std::move(wipeStmt));

    auto assignExpr = std::make_unique<Expr>();
    assignExpr->kind = Expr::Kind::Assign;
    assignExpr->assign.op = AssignOp::Assign;
    assignExpr->assign.lhs = std::move(targetExpr2);
    assignExpr->assign.rhs = ctx_.makeNullLiteral();

    auto assignStmt = std::make_unique<Stmt>();
    assignStmt->kind = Stmt::Kind::ExprStmt;
    assignStmt->expr_stmt = std::move(assignExpr);
    blockStmt->block.stmts.push_back(std::move(assignStmt));

    *stmt = std::move(*blockStmt);
}

void MemoryAndSugarPhase::lowerWipeStmt(Stmt* stmt) {
    if (!stmt || stmt->kind != Stmt::Kind::Wipe) return;

    lowerExpr(stmt->wipe_stmt.expr.get());

    auto wipeCall = std::make_unique<Expr>();
    wipeCall->kind = Expr::Kind::Postfix;
    wipeCall->postfix.base = ctx_.makeIdentExpr("__qwipe", false);

    Expr::PostfixOp callOp;
    callOp.kind = Expr::PostfixOp::Kind::Call;
    callOp.args.push_back(std::move(stmt->wipe_stmt.expr));

    auto sizeLit = std::make_unique<Expr>();
    sizeLit->kind = Expr::Kind::Literal;
    sizeLit->literal = std::make_unique<Literal>();
    sizeLit->literal->kind = Literal::Kind::Number;
    sizeLit->literal->value = "8";
    callOp.args.push_back(std::move(sizeLit));

    wipeCall->postfix.ops.push_back(std::move(callOp));

    stmt->kind = Stmt::Kind::ExprStmt;
    stmt->expr_stmt = std::move(wipeCall);
}

void MemoryAndSugarPhase::lowerForInStmt(Stmt* stmt) {
    if (!stmt || stmt->kind != Stmt::Kind::ForIn) return;

    bool hasVarType = (stmt->for_in_stmt.var_type != nullptr);
    std::unique_ptr<Type> varType = std::move(stmt->for_in_stmt.var_type);
    std::string varName = stmt->for_in_stmt.var_name;
    std::unique_ptr<Expr> iterableExpr = std::move(stmt->for_in_stmt.iterable);
    std::unique_ptr<Expr> whereCond = std::move(stmt->for_in_stmt.where_cond);
    std::unique_ptr<Stmt> loopBody = std::move(stmt->for_in_stmt.body);

    if (!iterableExpr) {
        throw std::runtime_error("Lowering error: 'for-in' loop is missing an iterable expression.");
    }

    std::string iterVar = "__iter_" + std::to_string(ctx_.err_var_counter++);
    std::string limitVar = "__limit_" + std::to_string(ctx_.err_var_counter++);

    lowerExpr(iterableExpr.get());

    auto desugaredBlock = std::make_unique<Stmt>();
    desugaredBlock->kind = Stmt::Kind::Block;

    bool isRangeCall = iterableExpr && iterableExpr->kind == Expr::Kind::Postfix &&
                       iterableExpr->postfix.base && iterableExpr->postfix.base->kind == Expr::Kind::Ident &&
                       iterableExpr->postfix.base->ident && !iterableExpr->postfix.base->ident->parts.empty() &&
                       iterableExpr->postfix.base->ident->parts.back() == "range";

    if (isRangeCall && !iterableExpr->postfix.ops.empty()) {
        auto& callOp = iterableExpr->postfix.ops[0];

        std::unique_ptr<Expr> startExpr;
        std::unique_ptr<Expr> endExpr;
        std::unique_ptr<Expr> stepExpr;

        if (callOp.args.size() == 1) {
            auto zeroLit = std::make_unique<Expr>();
            zeroLit->kind = Expr::Kind::Literal;
            zeroLit->literal = std::make_unique<Literal>();
            zeroLit->literal->kind = Literal::Kind::Number;
            zeroLit->literal->value = "0";
            startExpr = std::move(zeroLit);
            endExpr = ctx_.cloneExpr(callOp.args[0].get());
        } else if (callOp.args.size() >= 2) {
            startExpr = ctx_.cloneExpr(callOp.args[0].get());
            endExpr = ctx_.cloneExpr(callOp.args[1].get());
        }

        if (callOp.args.size() >= 3) {
            stepExpr = ctx_.cloneExpr(callOp.args[2].get());
        } else {
            auto oneLit = std::make_unique<Expr>();
            oneLit->kind = Expr::Kind::Literal;
            oneLit->literal = std::make_unique<Literal>();
            oneLit->literal->kind = Literal::Kind::Number;
            oneLit->literal->value = "1";
            stepExpr = std::move(oneLit);
        }

        VarDecl iterDecl;
        iterDecl.type = hasVarType ? ctx_.cloneType(varType.get()) : nullptr;
        if (!iterDecl.type) {
            iterDecl.type = std::make_unique<Type>();
            iterDecl.type->base = std::make_unique<QualifiedName>();
            iterDecl.type->base->parts = {"i32"};
        }

        auto limitTypeCopy = ctx_.cloneType(iterDecl.type.get());

        VarDecl::Item iterItem;
        iterItem.name = iterVar;
        iterItem.init = std::move(startExpr);
        iterDecl.items.push_back(std::move(iterItem));

        auto iterDeclStmt = std::make_unique<Stmt>();
        iterDeclStmt->kind = Stmt::Kind::VarDecl;
        iterDeclStmt->var_decl = std::move(iterDecl);
        desugaredBlock->block.stmts.push_back(std::move(iterDeclStmt));

        VarDecl limitDecl;
        limitDecl.type = std::move(limitTypeCopy);
        VarDecl::Item limitItem;
        limitItem.name = limitVar;
        limitItem.init = std::move(endExpr);
        limitDecl.items.push_back(std::move(limitItem));

        auto limitDeclStmt = std::make_unique<Stmt>();
        limitDeclStmt->kind = Stmt::Kind::VarDecl;
        limitDeclStmt->var_decl = std::move(limitDecl);
        desugaredBlock->block.stmts.push_back(std::move(limitDeclStmt));

        auto whileStmt = std::make_unique<Stmt>();
        whileStmt->kind = Stmt::Kind::While;

        auto condExpr = std::make_unique<Expr>();
        condExpr->kind = Expr::Kind::Binary;
        condExpr->binary.op = BinaryOp::Lt;
        condExpr->binary.lhs = ctx_.makeIdentExpr(iterVar);
        condExpr->binary.rhs = ctx_.makeIdentExpr(limitVar);
        whileStmt->while_stmt.cond = std::move(condExpr);

        auto bodyBlock = std::make_unique<Stmt>();
        bodyBlock->kind = Stmt::Kind::Block;

        if (hasVarType) {
            VarDecl varDecl;
            varDecl.type = ctx_.cloneType(varType.get());
            VarDecl::Item varItem;
            varItem.name = varName;
            varItem.init = ctx_.makeIdentExpr(iterVar);
            varDecl.items.push_back(std::move(varItem));

            auto varDeclStmt = std::make_unique<Stmt>();
            varDeclStmt->kind = Stmt::Kind::VarDecl;
            varDeclStmt->var_decl = std::move(varDecl);
            bodyBlock->block.stmts.push_back(std::move(varDeclStmt));
        } else {
            auto assignExpr = std::make_unique<Expr>();
            assignExpr->kind = Expr::Kind::Assign;
            assignExpr->assign.op = AssignOp::Assign;
            assignExpr->assign.lhs = ctx_.makeIdentExpr(varName);
            assignExpr->assign.rhs = ctx_.makeIdentExpr(iterVar);

            auto assignStmt = std::make_unique<Stmt>();
            assignStmt->kind = Stmt::Kind::ExprStmt;
            assignStmt->expr_stmt = std::move(assignExpr);
            bodyBlock->block.stmts.push_back(std::move(assignStmt));
        }

        if (whereCond) {
            auto ifGuard = std::make_unique<Expr>();
            ifGuard->kind = Expr::Kind::Unary;
            ifGuard->unary.op = UnaryOp::Not;
            ifGuard->unary.expr = ctx_.cloneExpr(whereCond.get());
            lowerExpr(ifGuard->unary.expr.get());

            auto guardIfStmt = std::make_unique<Stmt>();
            guardIfStmt->kind = Stmt::Kind::If;
            guardIfStmt->if_stmt.cond = std::move(ifGuard);

            auto thenBlock = std::make_unique<Stmt>();
            thenBlock->kind = Stmt::Kind::Block;

            auto incAssignForContinue = std::make_unique<Expr>();
            incAssignForContinue->kind = Expr::Kind::Assign;
            incAssignForContinue->assign.op = AssignOp::Assign;
            incAssignForContinue->assign.lhs = ctx_.makeIdentExpr(iterVar);

            auto addExprForCont = std::make_unique<Expr>();
            addExprForCont->kind = Expr::Kind::Binary;
            addExprForCont->binary.op = BinaryOp::Add;
            addExprForCont->binary.lhs = ctx_.makeIdentExpr(iterVar);
            addExprForCont->binary.rhs = ctx_.cloneExpr(stepExpr.get());
            incAssignForContinue->assign.rhs = std::move(addExprForCont);

            auto incStmtForCont = std::make_unique<Stmt>();
            incStmtForCont->kind = Stmt::Kind::ExprStmt;
            incStmtForCont->expr_stmt = std::move(incAssignForContinue);
            thenBlock->block.stmts.push_back(std::move(incStmtForCont));

            auto continueStmt = std::make_unique<Stmt>();
            continueStmt->kind = Stmt::Kind::Continue;
            thenBlock->block.stmts.push_back(std::move(continueStmt));

            guardIfStmt->if_stmt.then_block = std::move(thenBlock);
            bodyBlock->block.stmts.push_back(std::move(guardIfStmt));
        }

        if (loopBody) {
            if (loopBody->kind == Stmt::Kind::Block) {
                for (auto& child : loopBody->block.stmts) {
                    bodyBlock->block.stmts.push_back(std::move(child));
                }
            } else {
                bodyBlock->block.stmts.push_back(std::move(loopBody));
            }
        }

        auto incAssign = std::make_unique<Expr>();
        incAssign->kind = Expr::Kind::Assign;
        incAssign->assign.op = AssignOp::Assign;
        incAssign->assign.lhs = ctx_.makeIdentExpr(iterVar);

        auto addExpr = std::make_unique<Expr>();
        addExpr->kind = Expr::Kind::Binary;
        addExpr->binary.op = BinaryOp::Add;
        addExpr->binary.lhs = ctx_.makeIdentExpr(iterVar);
        addExpr->binary.rhs = std::move(stepExpr);
        incAssign->assign.rhs = std::move(addExpr);

        auto incStmt = std::make_unique<Stmt>();
        incStmt->kind = Stmt::Kind::ExprStmt;
        incStmt->expr_stmt = std::move(incAssign);
        bodyBlock->block.stmts.push_back(std::move(incStmt));

        whileStmt->while_stmt.body = std::move(bodyBlock);
        desugaredBlock->block.stmts.push_back(std::move(whileStmt));

        *stmt = std::move(*desugaredBlock);
        lowerStmt(stmt);
    }
}

void MemoryAndSugarPhase::collectAndLowerCoalesceInExpr(Expr* expr, std::vector<std::unique_ptr<Stmt>>& prefixStmts) {
    if (!expr) return;

    switch (expr->kind) {
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            collectAndLowerCoalesceInExpr(expr->unary.expr.get(), prefixStmts);
            break;
        case Expr::Kind::Try:
            collectAndLowerCoalesceInExpr(expr->try_expr.expr.get(), prefixStmts);
            break;
        case Expr::Kind::Group:
            collectAndLowerCoalesceInExpr(expr->group.expr.get(), prefixStmts);
            break;
        case Expr::Kind::Cast:
            collectAndLowerCoalesceInExpr(expr->cast.base.get(), prefixStmts);
            break;
        case Expr::Kind::Assign:
            collectAndLowerCoalesceInExpr(expr->assign.lhs.get(), prefixStmts);
            collectAndLowerCoalesceInExpr(expr->assign.rhs.get(), prefixStmts);
            break;
        case Expr::Kind::Ternary:
            collectAndLowerCoalesceInExpr(expr->ternary.cond.get(), prefixStmts);
            collectAndLowerCoalesceInExpr(expr->ternary.then_expr.get(), prefixStmts);
            collectAndLowerCoalesceInExpr(expr->ternary.else_expr.get(), prefixStmts);
            break;
        case Expr::Kind::Postfix:
            collectAndLowerCoalesceInExpr(expr->postfix.base.get(), prefixStmts);
            for (auto& op : expr->postfix.ops) {
                for (auto& a : op.args) collectAndLowerCoalesceInExpr(a.get(), prefixStmts);
                if (op.index) collectAndLowerCoalesceInExpr(op.index.get(), prefixStmts);
            }
            break;
        case Expr::Kind::StructInit:
            for (auto& f : expr->struct_init.fields) collectAndLowerCoalesceInExpr(f.second.get(), prefixStmts);
            break;
        case Expr::Kind::ArrayLiteral:
            for (auto& item : expr->array_items) collectAndLowerCoalesceInExpr(item.get(), prefixStmts);
            break;
        case Expr::Kind::Intrinsic:
            for (auto& a : expr->intrinsic.args) collectAndLowerCoalesceInExpr(a.get(), prefixStmts);
            break;
        case Expr::Kind::Binary: {
            collectAndLowerCoalesceInExpr(expr->binary.lhs.get(), prefixStmts);
            collectAndLowerCoalesceInExpr(expr->binary.rhs.get(), prefixStmts);

            if (expr->binary.op == BinaryOp::Coalesce) {
                auto lhs = std::move(expr->binary.lhs);
                auto rhs = std::move(expr->binary.rhs);

                if (lhs && lhs->kind == Expr::Kind::Literal &&
                    lhs->literal && lhs->literal->kind == Literal::Kind::Null) {
                    if (rhs) {
                        *expr = std::move(*rhs);
                    }
                    return;
                }

                std::string varName = ctx_.nextCoalesceVarName();

                VarDecl decl;
                auto ptrType = std::make_unique<Type>();
                ptrType->base = std::make_unique<QualifiedName>();
                ptrType->base->parts.push_back("ptr");
                decl.type = std::move(ptrType);

                VarDecl::Item item;
                item.name = varName;
                item.init = std::move(lhs);
                decl.items.push_back(std::move(item));

                auto declStmt = std::make_unique<Stmt>();
                declStmt->kind = Stmt::Kind::VarDecl;
                declStmt->var_decl = std::move(decl);
                prefixStmts.push_back(std::move(declStmt));

                auto assignExpr = std::make_unique<Expr>();
                assignExpr->kind = Expr::Kind::Assign;
                assignExpr->assign.op = AssignOp::Assign;
                assignExpr->assign.lhs = ctx_.makeIdentExpr(varName);
                assignExpr->assign.rhs = std::move(rhs);

                auto assignStmt = std::make_unique<Stmt>();
                assignStmt->kind = Stmt::Kind::ExprStmt;
                assignStmt->expr_stmt = std::move(assignExpr);

                auto thenBlock = std::make_unique<Stmt>();
                thenBlock->kind = Stmt::Kind::Block;
                thenBlock->block.stmts.push_back(std::move(assignStmt));

                auto condExpr = std::make_unique<Expr>();
                condExpr->kind = Expr::Kind::Binary;
                condExpr->binary.op = BinaryOp::Eq;
                condExpr->binary.lhs = ctx_.makeIdentExpr(varName);
                condExpr->binary.rhs = ctx_.makeNullLiteral();

                auto ifStmt = std::make_unique<Stmt>();
                ifStmt->kind = Stmt::Kind::If;
                ifStmt->if_stmt.cond = std::move(condExpr);
                ifStmt->if_stmt.then_block = std::move(thenBlock);

                prefixStmts.push_back(std::move(ifStmt));

                auto replacement = ctx_.makeIdentExpr(varName);
                *expr = std::move(*replacement);
            }
            break;
        }
        default:
            break;
    }
}

void MemoryAndSugarPhase::lowerStmtList(std::vector<std::unique_ptr<Stmt>>& stmts) {
    std::vector<std::unique_ptr<Stmt>> expanded;
    expanded.reserve(stmts.size());

    for (auto& s : stmts) {
        if (!s) continue;

        if (s->kind == Stmt::Kind::VarDecl) {
            ctx_.recordVarStructType("", s->var_decl.type.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            std::vector<std::unique_ptr<Stmt>> suffixCtorCalls;

            for (auto& it : s->var_decl.items) {
                ctx_.recordVarStructType(it.name, s->var_decl.type.get());
                if (it.init) {
                    lowerExpr(it.init.get());
                    collectAndLowerCoalesceInExpr(it.init.get(), prefix);
                    ctx_.lowerConstructorCallInInit(it.name, it.init.get());

                    std::string ctorStruct;
                    if (ctx_.isConstructCallExpr(it.init.get(), ctorStruct)) {
                        auto callStmt = std::make_unique<Stmt>();
                        callStmt->kind = Stmt::Kind::ExprStmt;
                        callStmt->expr_stmt = std::move(it.init);
                        suffixCtorCalls.push_back(std::move(callStmt));
                    }
                }
                for (auto& a : it.args) {
                    if (a) {
                        lowerExpr(a.get());
                        collectAndLowerCoalesceInExpr(a.get(), prefix);
                    }
                }
            }

            for (auto& p : prefix) expanded.push_back(std::move(p));
            expanded.push_back(std::move(s));
            for (auto& cStmt : suffixCtorCalls) expanded.push_back(std::move(cStmt));
            continue;
        }

        lowerStmt(s.get());
        if (s->kind == Stmt::Kind::Block) {
            for (auto& child : s->block.stmts) {
                expanded.push_back(std::move(child));
            }
        } else {
            expanded.push_back(std::move(s));
        }
    }

    stmts = std::move(expanded);
}

void MemoryAndSugarPhase::lowerExpr(Expr* expr) {
    if (!expr) return;

    switch (expr->kind) {
        case Expr::Kind::New:
            lowerNewExpr(expr);
            break;
        case Expr::Kind::Postfix:
            lowerExpr(expr->postfix.base.get());
            for (auto& op : expr->postfix.ops) {
                for (auto& arg : op.args) lowerExpr(arg.get());
                if (op.index) lowerExpr(op.index.get());
            }
            break;
        case Expr::Kind::Unary:
        case Expr::Kind::Move:
            lowerExpr(expr->unary.expr.get());
            break;
        case Expr::Kind::Try:
            lowerExpr(expr->try_expr.expr.get());
            break;
        case Expr::Kind::Group:
            lowerExpr(expr->group.expr.get());
            break;
        case Expr::Kind::Binary:
            lowerExpr(expr->binary.lhs.get());
            lowerExpr(expr->binary.rhs.get());
            break;
        case Expr::Kind::Assign:
            lowerExpr(expr->assign.lhs.get());
            lowerExpr(expr->assign.rhs.get());
            break;
        case Expr::Kind::Ternary:
            lowerExpr(expr->ternary.cond.get());
            lowerExpr(expr->ternary.then_expr.get());
            lowerExpr(expr->ternary.else_expr.get());
            break;
        case Expr::Kind::Cast:
            lowerExpr(expr->cast.base.get());
            break;
        case Expr::Kind::StructInit:
            for (auto& f : expr->struct_init.fields) lowerExpr(f.second.get());
            break;
        case Expr::Kind::ArrayLiteral:
            for (auto& item : expr->array_items) lowerExpr(item.get());
            break;
        case Expr::Kind::Intrinsic: {
            if (expr->intrinsic.name == "sizeof") {
                size_t sz = ctx_.sizeofType(expr->intrinsic.type.get());
                auto lit = std::make_unique<Expr>();
                lit->kind = Expr::Kind::Literal;
                lit->file = expr->file;
                lit->line_start = expr->line_start;
                lit->column_start = expr->column_start;
                lit->literal = std::make_unique<Literal>();
                lit->literal->kind = Literal::Kind::Number;
                lit->literal->value = std::to_string(sz);
                *expr = std::move(*lit);
                break;
            }
            for (auto& a : expr->intrinsic.args) lowerExpr(a.get());
            break;
        }
        default:
            break;
    }
}

void MemoryAndSugarPhase::lowerStmt(Stmt* stmt) {
    if (!stmt) return;

    switch (stmt->kind) {
        case Stmt::Kind::ExprStmt: {
            lowerExpr(stmt->expr_stmt.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            collectAndLowerCoalesceInExpr(stmt->expr_stmt.get(), prefix);
            if (!prefix.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
                auto selfCopy = std::make_unique<Stmt>();
                selfCopy->kind = Stmt::Kind::ExprStmt;
                selfCopy->expr_stmt = std::move(stmt->expr_stmt);
                blk->block.stmts.push_back(std::move(selfCopy));
                *stmt = std::move(*blk);
            }
            break;
        }
        case Stmt::Kind::Return: {
            lowerExpr(stmt->return_values.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            collectAndLowerCoalesceInExpr(stmt->return_values.get(), prefix);
            if (!prefix.empty()) {
                auto blk = std::make_unique<Stmt>();
                blk->kind = Stmt::Kind::Block;
                for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
                auto retStmt = std::make_unique<Stmt>();
                retStmt->kind = Stmt::Kind::Return;
                retStmt->return_values = std::move(stmt->return_values);
                blk->block.stmts.push_back(std::move(retStmt));
                *stmt = std::move(*blk);
            }
            break;
        }
        case Stmt::Kind::ForIn:
            lowerForInStmt(stmt);
            break;
        case Stmt::Kind::VarDecl: {
            ctx_.recordVarStructType("", stmt->var_decl.type.get());
            std::vector<std::unique_ptr<Stmt>> prefix;
            std::vector<std::unique_ptr<Stmt>> expandedDecls;

            for (auto& it : stmt->var_decl.items) {
                ctx_.recordVarStructType(it.name, stmt->var_decl.type.get());
                bool isNewArrayAlloc = it.init && it.init->kind == Expr::Kind::New && !it.init->new_expr.array_dims.empty();

                if (isNewArrayAlloc) {
                    std::string typeName = (it.init->new_expr.type && !it.init->new_expr.type->parts.empty())
                        ? it.init->new_expr.type->parts.back() : "ptr";

                    auto targetTypeObj = std::make_unique<Type>();
                    targetTypeObj->base = std::make_unique<QualifiedName>();
                    targetTypeObj->base->parts = {typeName};
                    size_t baseSize = ctx_.sizeofType(targetTypeObj.get());

                    auto varDeclStmt = std::make_unique<Stmt>();
                    varDeclStmt->kind = Stmt::Kind::VarDecl;
                    VarDecl singleDecl;
                    singleDecl.type = ctx_.cloneType(stmt->var_decl.type.get());

                    VarDecl::Item declItem;
                    declItem.name = it.name;
                    declItem.init = std::move(it.init);
                    singleDecl.items.push_back(std::move(declItem));
                    varDeclStmt->var_decl = std::move(singleDecl);

                    lowerStmt(varDeclStmt.get());
                    expandedDecls.push_back(std::move(varDeclStmt));

                    std::string idxVar = "__i_" + std::to_string(ctx_.err_var_counter++);
                    auto idxDeclStmt = std::make_unique<Stmt>();
                    idxDeclStmt->kind = Stmt::Kind::VarDecl;
                    VarDecl idxVarDecl;
                    idxVarDecl.type = std::make_unique<Type>();
                    idxVarDecl.type->base = std::make_unique<QualifiedName>();
                    idxVarDecl.type->base->parts = {"i32"};

                    VarDecl::Item idxItem;
                    idxItem.name = idxVar;
                    auto zeroLit = std::make_unique<Expr>();
                    zeroLit->kind = Expr::Kind::Literal;
                    zeroLit->literal = std::make_unique<Literal>();
                    zeroLit->literal->kind = Literal::Kind::Number;
                    zeroLit->literal->value = "0";
                    idxItem.init = std::move(zeroLit);

                    idxVarDecl.items.push_back(std::move(idxItem));
                    idxDeclStmt->var_decl = std::move(idxVarDecl);
                    expandedDecls.push_back(std::move(idxDeclStmt));

                    auto whileStmt = std::make_unique<Stmt>();
                    whileStmt->kind = Stmt::Kind::While;

                    auto condExpr = std::make_unique<Expr>();
                    condExpr->kind = Expr::Kind::Binary;
                    condExpr->binary.op = BinaryOp::Lt;
                    condExpr->binary.lhs = ctx_.makeIdentExpr(idxVar);
                    condExpr->binary.rhs = ctx_.cloneExpr(varDeclStmt->var_decl.items[0].init->new_expr.array_dims[0].get());
                    whileStmt->while_stmt.cond = std::move(condExpr);

                    auto bodyBlock = std::make_unique<Stmt>();
                    bodyBlock->kind = Stmt::Kind::Block;

                    auto assignExpr = std::make_unique<Expr>();
                    assignExpr->kind = Expr::Kind::Assign;
                    assignExpr->assign.op = AssignOp::Assign;

                    auto indexAccess = std::make_unique<Expr>();
                    indexAccess->kind = Expr::Kind::Postfix;
                    indexAccess->postfix.base = ctx_.makeIdentExpr(it.name);
                    Expr::PostfixOp indexOp;
                    indexOp.kind = Expr::PostfixOp::Kind::Index;
                    indexOp.index = ctx_.makeIdentExpr(idxVar);
                    indexAccess->postfix.ops.push_back(std::move(indexOp));
                    assignExpr->assign.lhs = std::move(indexAccess);

                    auto allocCall = std::make_unique<Expr>();
                    allocCall->kind = Expr::Kind::Postfix;
                    allocCall->postfix.base = ctx_.makeIdentExpr("__qalloc", false);
                    Expr::PostfixOp callOp;
                    callOp.kind = Expr::PostfixOp::Kind::Call;
                    auto sizeLit = std::make_unique<Expr>();
                    sizeLit->kind = Expr::Kind::Literal;
                    sizeLit->literal = std::make_unique<Literal>();
                    sizeLit->literal->kind = Literal::Kind::Number;
                    sizeLit->literal->value = std::to_string(baseSize);
                    callOp.args.push_back(std::move(sizeLit));
                    allocCall->postfix.ops.push_back(std::move(callOp));
                    assignExpr->assign.rhs = std::move(allocCall);

                    auto assignStmt = std::make_unique<Stmt>();
                    assignStmt->kind = Stmt::Kind::ExprStmt;
                    assignStmt->expr_stmt = std::move(assignExpr);
                    bodyBlock->block.stmts.push_back(std::move(assignStmt));

                    auto incAssign = std::make_unique<Expr>();
                    incAssign->kind = Expr::Kind::Assign;
                    incAssign->assign.op = AssignOp::Assign;
                    incAssign->assign.lhs = ctx_.makeIdentExpr(idxVar);

                    auto addExpr = std::make_unique<Expr>();
                    addExpr->kind = Expr::Kind::Binary;
                    addExpr->binary.op = BinaryOp::Add;
                    addExpr->binary.lhs = ctx_.makeIdentExpr(idxVar);
                    auto oneLit = std::make_unique<Expr>();
                    oneLit->kind = Expr::Kind::Literal;
                    oneLit->literal = std::make_unique<Literal>();
                    oneLit->literal->kind = Literal::Kind::Number;
                    oneLit->literal->value = "1";
                    addExpr->binary.rhs = std::move(oneLit);
                    incAssign->assign.rhs = std::move(addExpr);

                    auto incStmt = std::make_unique<Stmt>();
                    incStmt->kind = Stmt::Kind::ExprStmt;
                    incStmt->expr_stmt = std::move(incAssign);
                    bodyBlock->block.stmts.push_back(std::move(incStmt));

                    whileStmt->while_stmt.body = std::move(bodyBlock);
                    expandedDecls.push_back(std::move(whileStmt));
                } else {
                    std::string ctorStructName;
std::vector<std::unique_ptr<Expr>> ctorArgs;
bool shouldCallCtorAfterInit = false;

if (it.init && it.init->kind == Expr::Kind::New && it.init->new_expr.array_dims.empty()) {
    std::string rawT = (it.init->new_expr.type && !it.init->new_expr.type->parts.empty())
        ? it.init->new_expr.type->parts.back() : "";
    std::string resT = ctx_.resolveKnownStructName(rawT);
    ctorStructName = !resT.empty() ? resT : rawT;
    if (!ctorStructName.empty() && ctx_.struct_has_ctor_.count(ctorStructName) > 0) {
        for (auto& a : it.init->new_expr.args) {
            ctorArgs.push_back(ctx_.cloneExpr(a.get()));
        }
        shouldCallCtorAfterInit = true;
    }
}
                    if (it.init) {
                        lowerExpr(it.init.get());
                        collectAndLowerCoalesceInExpr(it.init.get(), prefix);
                    }
                    for (auto& a : it.args) {
                        if (a) {
                            lowerExpr(a.get());
                            collectAndLowerCoalesceInExpr(a.get(), prefix);
                        }
                    }
                    if (shouldCallCtorAfterInit) {
    auto ctorCallExpr = makeConstructCallExpr(
        ctx_,
        ctorStructName,
        ctx_.makeIdentExpr(it.name, false),
        ctorArgs
    );
    lowerExpr(ctorCallExpr.get());
    auto callStmt = std::make_unique<Stmt>();
    callStmt->kind = Stmt::Kind::ExprStmt;
    callStmt->expr_stmt = std::move(ctorCallExpr);
    suffixCtorCalls.push_back(std::move(callStmt));
                    }
                }
            }

            if (!expandedDecls.empty()) {
    auto blk = std::make_unique<Stmt>();
    blk->kind = Stmt::Kind::Block;
    for (auto& d : expandedDecls) blk->block.stmts.push_back(std::move(d));
    *stmt = std::move(*blk);
} else if (!prefix.empty() || !suffixCtorCalls.empty()) {
    auto blk = std::make_unique<Stmt>();
    blk->kind = Stmt::Kind::Block;
    for (auto& p : prefix) blk->block.stmts.push_back(std::move(p));
    auto declStmt = std::make_unique<Stmt>();
    declStmt->kind = Stmt::Kind::VarDecl;
    declStmt->var_decl = std::move(stmt->var_decl);
    blk->block.stmts.push_back(std::move(declStmt));
    for (auto& cStmt : suffixCtorCalls) blk->block.stmts.push_back(std::move(cStmt));
    *stmt = std::move(*blk);
}

            break;
        }
        case Stmt::Kind::Block:
            lowerStmtList(stmt->block.stmts);
            break;
        case Stmt::Kind::If:
            if (stmt->if_stmt.cond) lowerExpr(stmt->if_stmt.cond.get());
            if (stmt->if_stmt.then_block) lowerStmt(stmt->if_stmt.then_block.get());
            for (auto& elif : stmt->if_stmt.elifs) {
                if (elif.cond) lowerExpr(elif.cond.get());
                if (elif.block) lowerStmt(elif.block.get());
            }
            if (stmt->if_stmt.else_block) lowerStmt(stmt->if_stmt.else_block.get());
            break;
        case Stmt::Kind::While:
            if (stmt->while_stmt.cond) lowerExpr(stmt->while_stmt.cond.get());
            if (stmt->while_stmt.body) lowerStmt(stmt->while_stmt.body.get());
            break;
        case Stmt::Kind::DoStmt:
            if (stmt->do_stmt.body) lowerStmt(stmt->do_stmt.body.get());
            if (stmt->do_stmt.cond) lowerExpr(stmt->do_stmt.cond.get());
            if (stmt->do_stmt.catch_body) lowerStmt(stmt->do_stmt.catch_body.get());
            break;
        case Stmt::Kind::SwitchCase:
            if (stmt->switch_stmt.expr) lowerExpr(stmt->switch_stmt.expr.get());
            for (auto& c : stmt->switch_stmt.cases) {
                for (auto& v : c.values) lowerExpr(v.get());
                if (c.body) lowerStmt(c.body.get());
            }
            break;
        case Stmt::Kind::Unsafe:
            if (stmt->unsafe_stmt.stmt) lowerStmt(stmt->unsafe_stmt.stmt.get());
            break;
        case Stmt::Kind::Drop:
            lowerDropStmt(stmt);
            break;
        case Stmt::Kind::Wipe:
            lowerWipeStmt(stmt);
            break;
        case Stmt::Kind::ThrowStmt:
            lowerExpr(stmt->throw_stmt.expr.get());
            break;
        default:
            break;
    }
}

void MemoryAndSugarPhase::lowerFunction(Function* func) {
    if (!func) return;
    if (func->body) lowerStmt(func->body.get());
}

void MemoryAndSugarPhase::run(FileProgram* program) {
    if (!program) return;
    for (auto& node : program->decls) {
        if (auto func = dynamic_cast<Function*>(node.get())) {
            lowerFunction(func);
        }
    }
}
