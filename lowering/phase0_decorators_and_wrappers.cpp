#include "phase0_decorators_and_wrappers.hpp"

namespace {

static std::unique_ptr<Type> cloneType0(const Type* src) {
    if (!src) return nullptr;
    auto out = std::make_unique<Type>();
    out->line_start = src->line_start;
    out->column_start = src->column_start;
    out->line_end = src->line_end;
    out->column_end = src->column_end;
    out->file = src->file;
    out->is_array = src->is_array;
    out->unsized_array = src->unsized_array;
    out->qualifiers = src->qualifiers;
    if (src->base) {
        out->base = std::make_unique<QualifiedName>();
        out->base->parts = src->base->parts;
        out->base->is_absolute = src->base->is_absolute;
    }
    for (const auto& m : src->modifiers) {
        TypeModifier cm;
        cm.kind = m.kind;
        for (const auto& fp : m.func_params) cm.func_params.push_back(cloneType0(fp.get()));
        cm.func_return = cloneType0(m.func_return.get());
        cm.throws_type = cloneType0(m.throws_type.get());
        out->modifiers.push_back(std::move(cm));
    }
    if (src->bit_width) {
        out->bit_width = std::make_unique<Literal>();
        out->bit_width->kind = src->bit_width->kind;
        out->bit_width->value = src->bit_width->value;
    }
    for (const auto& d : src->array_dims) {
        if (!d) continue;
        auto cd = std::make_unique<Literal>();
        cd->kind = d->kind;
        cd->value = d->value;
        out->array_dims.push_back(std::move(cd));
    }
    return out;
}

static std::unique_ptr<Expr> makeIdentExpr(const std::string& name) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Ident;
    e->ident = std::make_unique<QualifiedName>();
    e->ident->parts = {name};
    return e;
}

static std::unique_ptr<Expr> makeAddrOfIdent(const std::string& name) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Unary;
    e->unary.op = UnaryOp::Ref;
    e->unary.expr = makeIdentExpr(name);
    return e;
}

static std::unique_ptr<Expr> makeCallExpr(
    const std::string& callee,
    std::vector<std::unique_ptr<Expr>> args) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Postfix;
    e->postfix.base = makeIdentExpr(callee);
    Expr::PostfixOp call_op;
    call_op.kind = Expr::PostfixOp::Kind::Call;
    call_op.args = std::move(args);
    e->postfix.ops.push_back(std::move(call_op));
    return e;
}

static std::unique_ptr<Expr> makeMemberCallExpr(
    const std::string& obj,
    const std::string& method,
    std::vector<std::unique_ptr<Expr>> args) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Postfix;
    e->postfix.base = makeIdentExpr(obj);

    Expr::PostfixOp mem_op;
    mem_op.kind = Expr::PostfixOp::Kind::MemberAccess;
    mem_op.name = method;
    e->postfix.ops.push_back(std::move(mem_op));

    Expr::PostfixOp call_op;
    call_op.kind = Expr::PostfixOp::Kind::Call;
    call_op.args = std::move(args);
    e->postfix.ops.push_back(std::move(call_op));
    return e;
}

static std::string extractAnnotationName(const Annotation* ann) {
    if (!ann || !ann->expression) return "";
    if (ann->expression->kind == Expr::Kind::Ident &&
        ann->expression->ident &&
        !ann->expression->ident->parts.empty()) {
        return ann->expression->ident->parts.back();
    }
    if (ann->expression->kind == Expr::Kind::Postfix &&
        ann->expression->postfix.base &&
        ann->expression->postfix.base->kind == Expr::Kind::Ident &&
        ann->expression->postfix.base->ident &&
        !ann->expression->postfix.base->ident->parts.empty()) {
        return ann->expression->postfix.base->ident->parts.back();
    }
    return "";
}

} // namespace

void DecoratorAndWrapperPhase::collectWrappers(FileProgram* program) {
    global_wrappers_.clear();
    struct_wrappers_.clear();

    for (auto& node : program->decls) {
        if (auto fn = dynamic_cast<Function*>(node.get())) {
            if (fn->wrap.has_value() && fn->name && !fn->name->parts.empty()) {
                std::string wname = fn->name->parts.back();
                WrapperInfo info;
                info.name = wname;
                info.owner_struct = "";
                info.fn_node = fn;
                Function::Param wp;
                wp.type = std::move(fn->wrap->param_type);
                wp.name = std::move(fn->wrap->param_name);
                info.wrap_params.push_back(std::move(wp));
                fn->wrap.reset();
                global_wrappers_[wname] = std::move(info);
            }
        } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
            std::string st_name = (st->name && !st->name->parts.empty()) ? st->name->parts.back() : "";
            if (st_name.empty()) continue;
            for (auto& mem : st->members) {
                if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    if (mfn->wrap.has_value() && mfn->name && !mfn->name->parts.empty()) {
                        std::string wname = mfn->name->parts.back();
                        WrapperInfo info;
                        info.name = wname;
                        info.owner_struct = st_name;
                        info.fn_node = mfn;
                        Function::Param wp;
                        wp.type = std::move(mfn->wrap->param_type);
                        wp.name = std::move(mfn->wrap->param_name);
                        info.wrap_params.push_back(std::move(wp));
                        mfn->wrap.reset();
                        struct_wrappers_[st_name][wname] = std::move(info);
                    }
                }
            }
        }
    }
}

void DecoratorAndWrapperPhase::transformFunction(
    Function* target,
    const std::string& owner_struct,
    std::vector<std::unique_ptr<Node>>& out_decls,
    std::vector<std::unique_ptr<Node>>& out_struct_members) {
    if (!target || !target->name || target->name->parts.empty() || !target->annotation) {
        return;
    }

    std::string orig_name = target->name->parts.back();
    std::string hidden_name = "__wrap_orig_" + orig_name;

    auto orig_fn = std::make_unique<Function>();
    orig_fn->visibility = target->visibility;
    orig_fn->return_types = cloneType0(target->return_types.get());
    orig_fn->name = std::make_unique<QualifiedName>();
    orig_fn->name->parts = {hidden_name};
    for (const auto& p : target->params) {
        Function::Param cp;
        cp.type = cloneType0(p.type.get());
        cp.name = p.name;
        cp.init = nullptr;
        orig_fn->params.push_back(std::move(cp));
    }
    orig_fn->body = std::move(target->body);
    orig_fn->throws_type = cloneType0(target->throws_type.get());
    orig_fn->is_static = target->is_static;
    orig_fn->is_const = target->is_const;
    orig_fn->is_noreturn = target->is_noreturn;
    orig_fn->is_throws = target->is_throws;

    if (owner_struct.empty()) {
        out_decls.push_back(std::move(orig_fn));
    } else {
        out_struct_members.push_back(std::move(orig_fn));
    }

    std::vector<std::unique_ptr<Expr>> wrap_args;
    wrap_args.push_back(makeAddrOfIdent(hidden_name));
    for (const auto& p : target->params) {
        wrap_args.push_back(makeIdentExpr(p.name));
    }

    std::string dec_name = extractAnnotationName(target->annotation.get());
    std::unique_ptr<Expr> call_expr;
    if (!owner_struct.empty() &&
        struct_wrappers_.count(owner_struct) &&
        struct_wrappers_[owner_struct].count(dec_name)) {
        call_expr = makeMemberCallExpr("this", dec_name, std::move(wrap_args));
    } else {
        call_expr = makeCallExpr(dec_name, std::move(wrap_args));
    }

    auto body_block = std::make_unique<Stmt>();
    body_block->kind = Stmt::Kind::Block;

    bool is_void = !target->return_types ||
                   !target->return_types->base ||
                   target->return_types->base->parts.empty() ||
                   target->return_types->base->parts.back() == "void";

    if (is_void) {
        auto est = std::make_unique<Stmt>();
        est->kind = Stmt::Kind::ExprStmt;
        est->expr_stmt = std::move(call_expr);
        body_block->block.stmts.push_back(std::move(est));
    } else {
        auto ret = std::make_unique<Stmt>();
        ret->kind = Stmt::Kind::Return;
        ret->return_values = std::move(call_expr);
        body_block->block.stmts.push_back(std::move(ret));
    }

    target->body = std::move(body_block);
    target->annotation.reset();
}

void DecoratorAndWrapperPhase::run(FileProgram* program) {
    if (!program) return;

    collectWrappers(program);

    std::vector<std::unique_ptr<Node>> extra_top_decls;
    for (auto& node : program->decls) {
        if (auto fn = dynamic_cast<Function*>(node.get())) {
            if (fn->annotation) {
                std::vector<std::unique_ptr<Node>> dummy_members;
                transformFunction(fn, "", extra_top_decls, dummy_members);
            }
        } else if (auto st = dynamic_cast<StructDef*>(node.get())) {
            std::string st_name = (st->name && !st->name->parts.empty()) ? st->name->parts.back() : "";
            std::vector<std::unique_ptr<Node>> next_members;
            for (auto& mem : st->members) {
                if (auto mfn = dynamic_cast<Function*>(mem.get())) {
                    if (mfn->annotation) {
                        transformFunction(mfn, st_name, extra_top_decls, next_members);
                    }
                }
                next_members.push_back(std::move(mem));
            }
            st->members = std::move(next_members);
        }
    }

    for (auto& extra : extra_top_decls) {
        program->decls.push_back(std::move(extra));
    }
}
