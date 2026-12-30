#ifndef LEGAL_CONTENT_H
#define LEGAL_CONTENT_H

#include <stddef.h>

typedef enum {
    LEGAL_BLOCK_HEADING,
    LEGAL_BLOCK_SUBHEADING,
    LEGAL_BLOCK_PARAGRAPH,
    LEGAL_BLOCK_BULLET,
    LEGAL_BLOCK_META,
    LEGAL_BLOCK_CALLOUT,
    LEGAL_BLOCK_NOTE
} LegalBlockKind;

typedef struct {
    LegalBlockKind kind;
    const char *text;
} LegalBlock;

typedef struct {
    const char *title;
    const char *subtitle;
    const LegalBlock *blocks;
    size_t block_count;
} LegalDocument;

typedef enum {
    LEGAL_DOC_TERMS = 0,
    LEGAL_DOC_PRIVACY,
    LEGAL_DOC_CHILD_SAFETY,
    LEGAL_DOC_COUNT
} LegalDocumentId;

const LegalDocument *legal_document_get(LegalDocumentId id);

#endif
