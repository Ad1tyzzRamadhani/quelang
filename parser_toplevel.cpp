Visibility ParseState::parseVisibility() {
    if (match(TokenType::KW_PUBLIC))
        return Visibility::Public;

    return Visibility::Private;
}

bool ParseState::isInterfaceMethodAhead() {
    size_t save = pos;

    try {
        while (
            check(TokenType::KW_CONST) ||
            check(TokenType::KW_VOLATILE) ||
            check(TokenType::KW_ATOMIC)
        ) {
            advance();
        }

        if (check(TokenType::LPAREN)) {
            parseFuncPtrType({});
        } else {
            parseType();
        }

        if (!check(TokenType::IDENT)) {
            pos = save;
            return false;
        }

        advance();

        bool result = check(TokenType::LPAREN);
        pos = save;
        return result;
    } catch (...) {
        pos = save;
        return false;
    }
}

std::optional<WrapDecl> ParseState::parseWrapDecl() {
    consume(
        TokenType::KW_WRAP,
        "expected 'wrap' keyword"
    );

    consume(
        TokenType::LPAREN,
        "expected '(' after wrap"
    );

    WrapDecl wrap;

    // Parsing callback type
    wrap.param_type = parseType();

    if (!check(TokenType::IDENT))
        error("expected callback parameter name");

    wrap.param_name = advance().value;

    consume(
        TokenType::RPAREN,
        "expected ')' after wrapper parameter"
    );

    return wrap;
}

std::unique_ptr<WrapBinding> ParseState::parseWrapBinding() {

    auto binding = std::make_unique<WrapBinding>();

    binding->line_start = peek().line;
    binding->column_start = peek().column;
    binding->file = peek().file;

    consume(
        TokenType::KW_WRAP,
        "expected 'wrap' keyword"
    );

    binding->target = parseQualifiedName();

    consume(
        TokenType::LPAREN,
        "expected '(' after wrap target"
    );

    // Parameter mapping (jika digunakan)
    if (!check(TokenType::RPAREN)) {
        while (true) {

            if (!check(TokenType::IDENT))
                error("expected parameter name in wrap binding");

            binding->params.push_back(advance().value);

            if (!match(TokenType::COMMA))
                break;
        }
    }

    consume(
        TokenType::RPAREN,
        "expected ')' after wrap target parameters"
    );

    consume(
        TokenType::EQ,
        "expected '=' in wrap binding"
    );

    binding->wrapper = parseExpr();

    consume(
        TokenType::SEMICOLON,
        "expected ';' after wrap binding"
    );

    return binding;
}

bool ParseState::isWrapBindingAhead() {

    size_t save = pos;

    try {

        if (!match(TokenType::KW_WRAP))
            return false;

        // wrap (...) = fungsi wrapper declaration
        // wrap identifier (...) = binding

        if (!check(TokenType::IDENT)) {
            pos = save;
            return false;
        }

        parseQualifiedName();

        if (!check(TokenType::LPAREN)) {
            pos = save;
            return false;
        }

        advance();

        int depth = 1;

        while (
            depth > 0 &&
            !check(TokenType::EOF_TOKEN)
        ) {
            if (match(TokenType::LPAREN))
                depth++;
            else if (match(TokenType::RPAREN))
                depth--;
            else
                advance();
        }

        bool result =
            depth == 0 &&
            check(TokenType::EQ);

        pos = save;
        return result;

    } catch (...) {

        pos = save;
        return false;
    }
}

std::unique_ptr<FileProgram> ParseState::parseProgram() {

    auto program = std::make_unique<FileProgram>();

    if (!tokens.empty()) {
        program->file = tokens.front().file;
        program->line_start = tokens.front().line;
        program->column_start = tokens.front().column;
    }

    while (!check(TokenType::EOF_TOKEN)) {

        auto decl = parseTopLevelDecl();

        if (!decl)
            error("failed to parse top-level declaration");

        program->decls.push_back(std::move(decl));
    }

    if (!tokens.empty()) {
        program->line_end = tokens.back().line;
        program->column_end = tokens.back().column;
    }

    return program;
}

std::unique_ptr<Node> ParseState::parseTopLevelDecl() {
    std::unique_ptr<Annotation> annotation;

    if (check(TokenType::AT)) {
        annotation = parseAnnotation();
    }

    Visibility visibility = parseVisibility();

    switch (peek().type) {

        case TokenType::KW_NAMESPACE:
            return parseNamespaceDecl();

        case TokenType::KW_STRUCT:
            return parseStructDef(visibility);

        case TokenType::KW_ENUM:
            return parseEnumDef(visibility);

        case TokenType::KW_UNION:
            return parseUnionDef(visibility);
        case TokenType::KW_INTERFACE:
            return parseInterfaceDef(visibility);

        /*
         * Kalau nanti InterfaceDef sudah ada di AST:
         *
         * case TokenType::KW_INTERFACE:
         *     return parseInterfaceDef(visibility);
         */

        case TokenType::KW_STATIC:
        case TokenType::KW_EXTERN:
        case TokenType::KW_NORETURN:
            break;

        default:
            break;
    }

    /*
     * Setelah visibility/storage/attribute,
     * sisanya bisa merupakan:
     *
     *   Type IDENT (...)
     *   Type IDENT ...
     *
     * yaitu function atau global variable.
     */

    if (isForwardDeclAhead()) {
        return parseForwardDecl(visibility);
    }


    if (isWrapBindingAhead()) {
        return parseWrapBinding();
    }

    /*
     * Kalau setelah type + identifier terdapat '(',
     * berarti function definition.
     */
    if (isFunctionDeclarationAhead()) {
        if (annotation) {
            return parseFunction(visibility,std::move(annotation));
        }
        return parseFunction(visibility,std::move(annotation));
    }

    /*
     * Selain itu dianggap global variable.
     */
    auto var = parseVarDecl(visibility);

    consume(
        TokenType::SEMICOLON,
        "expected ';' after global variable declaration"
    );

    return std::make_unique<VarDecl>(std::move(var));
}

bool ParseState::isFunctionDeclarationAhead() {

    size_t save = pos;

    try {

        // Function attributes
        while (
            check(TokenType::KW_STATIC) ||
            check(TokenType::KW_NORETURN)
        ) {
            advance();
        }

        if (check(TokenType::KW_WRAP)) {
            parseWrapDecl();
        }

        // qualifiers
        while (
            check(TokenType::KW_CONST) ||
            check(TokenType::KW_VOLATILE) ||
            check(TokenType::KW_ATOMIC)
        ) {
            advance();
        }

        /*
         * Function type sebagai return type
         */
        if (check(TokenType::LPAREN)) {
            parseFuncPtrType({});
        } else {
            parseType();
        }

        if (!check(TokenType::IDENT)) {
            pos = save;
            return false;
        }

        advance();

        bool result = check(TokenType::LPAREN);

        pos = save;
        return result;

    } catch (...) {

        pos = save;
        return false;
    }
}

bool ParseState::isForwardDeclAhead() {

    size_t save = pos;

    try {

        /*
         * -------------------------------------------------
         * Function / declaration attributes
         * -------------------------------------------------
         */
        while (
            check(TokenType::KW_STATIC) ||
            check(TokenType::KW_EXTERN) ||
            check(TokenType::KW_NORETURN)
        ) {
            advance();
        }

        /*
         * -------------------------------------------------
         * struct Foo;
         * -------------------------------------------------
         */
        if (check(TokenType::KW_STRUCT)) {

            advance();

            /*
             * Nama struct
             */
            if (!check(TokenType::IDENT)) {
                pos = save;
                return false;
            }

            parseQualifiedName();

            /*
             * Forward struct harus langsung ';'
             *
             * struct Foo;
             */
            bool result = check(TokenType::SEMICOLON);

            pos = save;
            return result;
        }

        /*
         * -------------------------------------------------
         * Function forward declaration
         * -------------------------------------------------
         *
         * int foo(...);
         *
         * static int foo(...);
         * extern int foo(...);
         * noreturn int foo(...);
         *
         * atau return type function pointer:
         *
         * (int()) foo(...);
         */
        while (
            check(TokenType::KW_CONST) ||
            check(TokenType::KW_VOLATILE) ||
            check(TokenType::KW_ATOMIC)
        ) {
            advance();
        }

        /*
         * Return type
         */
        if (check(TokenType::LPAREN)) {
            parseFuncPtrType({});
        } else {
            parseType();
        }

        /*
         * Function name
         */
        if (!check(TokenType::IDENT)) {
            pos = save;
            return false;
        }

        advance();

        /*
         * Harus function:
         *
         * int foo(...)
         *        ^
         */
        if (!check(TokenType::LPAREN)) {
            pos = save;
            return false;
        }

        /*
         * Lewati parameter list hanya untuk lookahead.
         */
        int depth = 0;

        do {
            if (check(TokenType::LPAREN)) {
                depth++;
            }
            else if (check(TokenType::RPAREN)) {
                depth--;
            }

            advance();

        } while (
            depth > 0 &&
            !check(TokenType::EOF_TOKEN)
        );

        /*
         * Setelah ')' boleh:
         *
         * const ;
         * co ;
         * co const ;
         * ;
         */

        match(TokenType::KW_CONST);

        if (match(TokenType::KW_THROW)) {
            parseType();
        }

        bool result = check(TokenType::SEMICOLON);

        pos = save;
        return result;

    } catch (...) {

        pos = save;
        return false;
    }
}

std::unique_ptr<Function> ParseState::parseFunction(Visibility visibility,std::unique_ptr<Annotation> annotation = nullptr) {

    auto fn = std::make_unique<Function>();
    fn->annotation = std::move(annotation);

    fn->visibility = visibility;

    fn->line_start = peek().line;
    fn->column_start = peek().column;
    fn->file = peek().file;

    /*
     * FunctionAttr*
     */
    while (true) {

        if (match(TokenType::KW_STATIC)) {
            fn->is_static = true;
            continue;
        }

        if (match(TokenType::KW_NORETURN)) {
            fn->is_noreturn = true;
            continue;
        }

        break;
    }

    if (check(TokenType::KW_WRAP)) {
        fn->wrap = parseWrapDecl();
    }

    /*
     * Return type
     */
    fn->return_types = parseType();

    /*
     * Function name
     */
    fn->name = parseQualifiedName();

    /*
     * (
     */
    consume(
        TokenType::LPAREN,
        "expected '(' after function name in function definition"
    );

    /*
     * ParamListOpt
     */
    if (!check(TokenType::RPAREN)) {

        while (true) {

            Function::Param param;

            param.type = parseType();

            if (!check(TokenType::IDENT))
                error("expected parameter identifier name in function definition");

            param.name = advance().value;

            if (match(TokenType::EQ)) {
                param.init = parseExpr();
            }

            fn->params.push_back(std::move(param));

            if (!match(TokenType::COMMA))
                break;
        }
    }

    consume(
        TokenType::RPAREN,
        "expected ')' to close parameter list in function definition"
    );

    /*
     * ConstOpt
     */
    if (match(TokenType::KW_CONST)) {
        fn->is_const = true;
    }

    if (match(TokenType::KW_THROW)) {
        fn->throws_type = parseType();
        fn->is_throws = true;
    }

    /*
     * Body
     */
    fn->body = parseBlock();

    return fn;
}

std::unique_ptr<ForwardDecl> ParseState::parseForwardDecl(Visibility visibility) {

    auto decl = std::make_unique<ForwardDecl>();

    decl->visibility = visibility;

    decl->line_start = peek().line;
    decl->column_start = peek().column;
    decl->file = peek().file;

    /*
     * struct Foo;
     */
    if (match(TokenType::KW_STRUCT)) {

        decl->kind = ForwardDecl::Kind::Struct;

        decl->name = parseQualifiedName();

        consume(
            TokenType::SEMICOLON,
            "expected ';' after struct forward declaration"
        );

        return decl;
    }

    /*
     * Function forward declaration
     */
    decl->kind = ForwardDecl::Kind::Function;

    while (true) {

        if (match(TokenType::KW_STATIC)) {
            decl->is_static = true;
            continue;
        }

        if (match(TokenType::KW_EXTERN)) {
            decl->is_extern = true;
            continue;
        }

        if (match(TokenType::KW_NORETURN)) {
            decl->is_noreturn = true;
            continue;
        }

        break;
    }

    decl->return_types = parseType();

    decl->name = parseQualifiedName();

    consume(
        TokenType::LPAREN,
        "expected '(' after function name in function forward declaration"
    );

    if (!check(TokenType::RPAREN)) {

        while (true) {

            auto paramType = parseType();

            /*
             * ForwardDecl hanya menyimpan Type parameter,
             * sesuai AST sekarang.
             */
            decl->params.push_back(std::move(paramType));

            /*
             * Grammar Forward Function menggunakan
             * FunctionDecl -> ParamList, sehingga parameter
             * sebenarnya punya nama.
             *
             * Kalau nama parameter tidak disimpan,
             * consume saja.
             */
            if (check(TokenType::IDENT))
                advance();

            if (!match(TokenType::COMMA))
                break;
        }
    }

    consume(
        TokenType::RPAREN,
        "expected ')' to close parameter list in function forward declaration"
    );

    /*
     * const
     */
    if (match(TokenType::KW_CONST)) {
        decl->is_const = true;
    }

    if (match(TokenType::KW_THROW)) {
        decl->throws_type = parseType();
        decl->is_throws = true;
    }

    consume(
        TokenType::SEMICOLON,
        "expected ';' after function forward declaration"
    );

    return decl;
}

std::unique_ptr<NamespaceDecl> ParseState::parseNamespaceDecl() {

    auto ns = std::make_unique<NamespaceDecl>();

    ns->line_start = peek().line;
    ns->column_start = peek().column;
    ns->file = peek().file;

    consume(
        TokenType::KW_NAMESPACE,
        "expected 'namespace' keyword"
    );

    ns->name = parseQualifiedName();

    consume(
        TokenType::LBRACE,
        "expected '{' to open namespace block"
    );

    while (!check(TokenType::RBRACE) &&
           !check(TokenType::EOF_TOKEN)) {

        ns->items.push_back(
            parseTopLevelDecl()
        );
    }

    consume(
        TokenType::RBRACE,
        "expected '}' to close namespace block"
    );

    return ns;
}

std::unique_ptr<InterfaceDef> ParseState::parseInterfaceDef(Visibility visibility) {

    auto iface = std::make_unique<InterfaceDef>();

    iface->visibility = visibility;
    iface->line_start = peek().line;
    iface->column_start = peek().column;
    iface->file = peek().file;

    consume(
        TokenType::KW_INTERFACE,
        "expected 'interface' keyword"
    );

    iface->name = parseQualifiedName();

    consume(
        TokenType::LBRACE,
        "expected '{' to open interface body block"
    );

    while (!check(TokenType::RBRACE) &&
           !check(TokenType::EOF_TOKEN)) {

        // Jika pola berikutnya adalah `Type ident(...)` -> deklarasi method interface
        // Jika bukan -> field statis `Type ident;`
        if (isInterfaceMethodAhead()) {
            InterfaceMethod method;
            method.line_start = peek().line;
            method.column_start = peek().column;
            method.file = peek().file;

            method.return_types = parseType();

            if (!check(TokenType::IDENT))
                error("expected method name in interface declaration");

            method.name = advance().value;

            consume(TokenType::LPAREN, "expected '(' after interface method name");

            if (!check(TokenType::RPAREN)) {
                while (true) {
                    InterfaceMethod::Param param;
                    param.type = parseType();

                    if (!check(TokenType::IDENT))
                        error("expected parameter identifier name in interface method");

                    param.name = advance().value;

                    if (match(TokenType::EQ)) {
                        param.init = parseExpr();
                    }

                    method.params.push_back(std::move(param));

                    if (!match(TokenType::COMMA))
                        break;
                }
            }

            consume(TokenType::RPAREN, "expected ')' to close parameter list in interface method");

            if (match(TokenType::KW_CONST)) {
                method.is_const = true;
            }

            if (match(TokenType::KW_THROW)) {
                method.throws_type = parseType();
                method.is_throws = true;
            }

            consume(TokenType::SEMICOLON, "expected ';' after interface method declaration");

            iface->methods.push_back(std::move(method));
        } else {
            UnionDef::Field field;

            field.type = parseType();

            if (!check(TokenType::IDENT))
                error("expected field name in interface declaration");

            field.name = advance().value;

            consume(TokenType::SEMICOLON, "expected ';' after interface field declaration");

            iface->fields.push_back(std::move(field));
        }
    }

    consume(
        TokenType::RBRACE,
        "expected '}' to close interface body block"
    );

    return iface;
}

std::unique_ptr<StructDef> ParseState::parseStructDef(Visibility visibility) {

    auto st = std::make_unique<StructDef>();

    st->visibility = visibility;

    st->line_start = peek().line;
    st->column_start = peek().column;
    st->file = peek().file;

    consume(
        TokenType::KW_STRUCT,
        "expected 'struct' keyword"
    );

    st->name = parseQualifiedName();

    if (match(TokenType::COLON)) {
        st->base = parseQualifiedName();
        /*consume(
            TokenType::RPAREN,
            "expected ')' after base interface name in struct declaration"
        );*/
    }

    consume(
        TokenType::LBRACE,
        "expected '{' to open struct body block"
    );

    while (!check(TokenType::RBRACE) &&
           !check(TokenType::EOF_TOKEN)) {

        /*
         * constructor
         */
        if (check(TokenType::KW_CONSTRUCT)) {

            auto ctor = std::make_unique<Constructor>();

            advance();

            consume(TokenType::LPAREN,"expected '(' after constructor keyword");

            if (!check(TokenType::RPAREN)) {

                while (true) {

                    Constructor::Param param;

                    param.type = parseType();

                    if (!check(TokenType::IDENT))
                        error("expected constructor parameter identifier name");

                    param.name = advance().value;

                    if (match(TokenType::EQ))
                        param.init = parseExpr();

                    ctor->params.push_back(
                        std::move(param)
                    );

                    if (!match(TokenType::COMMA))
                        break;
                }
            }

            consume(TokenType::RPAREN,"expected ')' to close constructor parameter list");

            ctor->body = parseBlock();

            st->ctor = std::move(ctor);

            continue;
        }

        if (check(TokenType::KW_DEFAULT) && peek(1).type == TokenType::LPAREN) {

            auto ctor = std::make_unique<Constructor>();

            advance();

            consume(TokenType::LPAREN,"expected '(' after default constructor keyword");

            if (!check(TokenType::RPAREN)) {
                error("default constructor must not accept any parameters");
            }

            consume(TokenType::RPAREN,"expected ')' to close default constructor parameter list");

            ctor->body = parseBlock();

            st->default_ctor = std::move(ctor);

            continue;
        }

        /*
         * destructor
         */
        if (check(TokenType::KW_DROP)) {

            auto dtor = std::make_unique<Destructor>();

            advance();

            consume(TokenType::LPAREN,"expected '(' after drop keyword");
            consume(
                TokenType::RPAREN,
                "expected ')' to close drop destructor parameter list"
            );

            dtor->body = parseBlock();

            st->dtor = std::move(dtor);

            continue;
        }

        /*
         * default = field;
         */
        if (match(TokenType::KW_DEFAULT)) {

            consume(
                TokenType::EQ,
                "expected '=' after default keyword"
            );

            if (!check(TokenType::IDENT))
                error("expected default field identifier name");

            st->default_field = advance().value;

            consume(
                TokenType::SEMICOLON,
                "expected ';' after default field declaration"
            );

            continue;
        }

        std::unique_ptr<Annotation> annotation;

        if (check(TokenType::AT)) {
            annotation = parseAnnotation();
        }
        
        Visibility method_vis = parseVisibility();
        /*
         * nested struct
         */
        if (check(TokenType::KW_STRUCT)) {
            st->members.push_back(
                parseStructDef(method_vis)
            );
            continue;
        }

        /*
         * nested enum
         */
        if (check(TokenType::KW_ENUM)) {
            st->members.push_back(
                parseEnumDef(method_vis)
            );
            continue;
        }

        /*
         * nested union
         */
        if (check(TokenType::KW_UNION)) {
            st->members.push_back(
                parseUnionDef(method_vis)
            );
            continue;
        }

        /*
         * function / field
         *
         * Ini butuh parser member-dispatcher yang lebih
         * lengkap daripada top-level.
         */
        if (isFunctionDeclarationAhead()) {

            st->members.push_back(
                parseFunction(method_vis, std::move(annotation))
            );

            continue;
        }

        /*
         * FieldDecl
         */
        auto field = parseVarDecl(method_vis);

        consume(
            TokenType::SEMICOLON,
            "expected ';' after struct field declaration"
        );

        st->members.push_back(
            std::make_unique<VarDecl>(std::move(field))
        );
    }

    consume(
        TokenType::RBRACE,
        "expected '}' to close struct body block"
    );

    return st;
}

std::unique_ptr<UnionDef> ParseState::parseUnionDef(Visibility visibility) {

    auto un = std::make_unique<UnionDef>();

    un->visibility = visibility;

    consume(
        TokenType::KW_UNION,
        "expected 'union' keyword"
    );

    un->name = parseQualifiedName();
    un->line_start = peek().line;
    un->column_start = peek().column;
    un->file = peek().file;

    consume(
        TokenType::LBRACE,
        "expected '{' to open union body block"
    );

    while (!check(TokenType::RBRACE) &&
           !check(TokenType::EOF_TOKEN)) {

        if (match(TokenType::KW_DEFAULT)) {

            consume(
                TokenType::EQ,
                "expected '=' after default keyword in union"
            );

            if (!check(TokenType::IDENT))
                error("expected union default field identifier name");

            un->default_field = advance().value;

            consume(
                TokenType::SEMICOLON,
                "expected ';' after union default field declaration"
            );

            continue;
        }

        UnionDef::Field field;

        field.type = parseType();

        if (!check(TokenType::IDENT))
            error("expected union field identifier name");

        field.name = advance().value;

        consume(
            TokenType::SEMICOLON,
            "expected ';' after union field declaration"
        );

        un->fields.push_back(
            std::move(field)
        );
    }

    consume(
        TokenType::RBRACE,
        "expected '}' to close union body block"
    );

    return un;
}

std::unique_ptr<EnumDef> ParseState::parseEnumDef(Visibility visibility) {

    auto en = std::make_unique<EnumDef>();

    en->visibility = visibility;
    en->line_start = peek().line;
    en->column_start = peek().column;
    en->file = peek().file;

    consume(
        TokenType::KW_ENUM,
        "expected 'enum' keyword"
    );

    en->name = parseQualifiedName();

    /*
     * EnumBaseOpt
     */
    if (match(TokenType::COLON)) {
        en->underlying_type = parseType();
    }

    consume(
        TokenType::LBRACE,
        "expected '{' to open enum body block"
    );

    if (!check(TokenType::RBRACE)) {

        while (true) {

            if (!check(TokenType::IDENT))
                error("expected enum item identifier name");

            EnumDef::Item item;

            item.name = advance().value;

            if (match(TokenType::EQ)) {
                item.value = parseExpr();
            }

            en->items.push_back(
                std::move(item)
            );

            if (!match(TokenType::COMMA))
                break;

            /*
             * trailing comma
             */
            if (check(TokenType::RBRACE))
                break;
        }
    }

    consume(
        TokenType::RBRACE,
        "expected '}' to close enum body block"
    );

    return en;
}

