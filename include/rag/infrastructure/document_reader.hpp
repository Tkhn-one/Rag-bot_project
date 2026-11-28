#pragma once
#include "rag/infrastructure/adapters.hpp"
namespace rag {
class DocumentReader final : public rag::IDocumentReader {
public:
    rag::Result<rag::ExtractedDocument> read(const std::filesystem::path& path) const override {
        const rag::IDocumentReader* readers[] = {&txt_, &pdf_, &docx_};
        for (const auto* reader : readers) {
            auto result = reader->read(path);
            const auto* error = std::get_if<rag::AppError>(&result);
            if (!error || *error != rag::AppError::UnsupportedFormat) {
                return result;
            }
        }
        return rag::AppError::UnsupportedFormat;
    }

private:
    rag::TxtReader txt_;
    rag::PdfReader pdf_;
    rag::DocxReader docx_;
};

} // namespace rag
