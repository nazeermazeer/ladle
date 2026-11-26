
#include <memory>
#include <string>

#ifndef app
#define app

class App {
public:
    App();
    ~App();

    void capture();
    void finish();
    void encode();

private:
    std::string ffmpeg_error_string(int errnum);

    struct impl;
    std::unique_ptr<impl> pimpl;
};

#endif